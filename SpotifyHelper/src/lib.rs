//! ReSkate's Spotify Connect device (librespot), built into ReSkate.dll.
//!
//! The game is a device in the player's Spotify app ("ReSkate"), and what Spotify plays on it
//! goes to the game (Extension/Music/spotify_device.cpp), which starts this once:
//!   `sound`  is given the sound as it is to be heard: 32-bit float samples, stereo, 44100 Hz.
//!            It returns when the game has room for more, which is what keeps Spotify at the
//!            speed of the game.
//!   `told`   is given a line for each thing the game is told, with tabs between its parts:
//!              READY                      the device is in Spotify's list (on this network)
//!              CONNECTED <user>           a Spotify account is using it
//!              DISCONNECTED
//!              TRACK <uri> <artist> <title> <cover address> <milliseconds>
//!              STATE playing|paused|stopped [<milliseconds>]   and where in the song it is
//!              AT <milliseconds>          the song was moved to there (a seek)
//!              LOG <text>                 this library's own log
//!              NO_KEY <uri> answered|unanswered     the key to this song did not come (said from
//!                                         the thread loading it): Spotify answered with an error
//!                                         (after librespot's "error audio key" line), or no answer
//!              ENDED                      it has stopped for good
//!   `reskate_spotify_ask` takes a line for each thing the game asks:
//!              activate                   play here, taking over from wherever Spotify plays
//!              transfer                   the same, bringing over what Spotify plays there
//!              play | pause | next | prev
//!              load <context uri> [<track uri>]     a playlist or album, at a track of it
//!              shuffle <context uri>                the same, in no order and over again
//!              tracks <index> <track uri>...        these tracks, at one of them
//!            (load and tracks keep the shuffle and repeat the player last set in Spotify)
//!            (load, shuffle and tracks come at most one a second, the last of them asked for
//!            winning: see `loads`)
//!              quit
//!            and one of its own: `retry <track uri>`, from its log (see `Log`).
//!
//! Who the account is comes from the Spotify app: picking the device there hands it over, and
//! it is kept (the cache folder) so the device is there the next time without being picked.

pub mod stream;

use std::cell::RefCell;
use std::collections::VecDeque;
use std::ffi::{c_char, CStr, CString};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::PathBuf;
use std::sync::{Arc, Mutex, OnceLock};
use std::time::Duration;

use futures_util::StreamExt;
use librespot_connect::{ConnectConfig, LoadContextOptions, LoadRequest, LoadRequestOptions, Options, PlayingTrack, Spirc};
use librespot_core::authentication::Credentials;
use librespot_core::cache::Cache;
use librespot_core::config::SessionConfig;
use librespot_core::error::ErrorKind;
use librespot_core::session::Session;
use librespot_discovery::{DeviceType, Discovery};
use librespot_metadata::audio::UniqueFields;
use librespot_playback::audio_backend::{Sink, SinkError, SinkResult};
use librespot_playback::config::{Bitrate, PlayerConfig};
use librespot_playback::convert::Converter;
use librespot_playback::decoder::AudioPacket;
use librespot_playback::mixer::softmixer::SoftMixer;
use librespot_playback::mixer::{Mixer, MixerConfig};
use librespot_playback::player::{Player, PlayerEvent};
use sha1::{Digest, Sha1};
use tokio::sync::mpsc;
use tokio::time::Instant;

type Sound = extern "C" fn(samples: *const f32, frames: u32);
type Told = extern "C" fn(line: *const c_char);

static SOUND: OnceLock<Sound> = OnceLock::new();
static TOLD: OnceLock<Told> = OnceLock::new();
static ASK: OnceLock<mpsc::UnboundedSender<String>> = OnceLock::new();

/// What the game is told: a line.
fn tell(parts: &[&str]) {
    let clean: Vec<String> = parts.iter().map(|part| part.replace(['\t', '\r', '\n', '\0'], " ")).collect();
    if let (Some(told), Ok(line)) = (TOLD.get(), CString::new(clean.join("\t"))) {
        told(line.as_ptr());
    }
}

// A song whose key Spotify did not give is loaded anyway, as if its sound were not locked
// (librespot does so for the few that are not): the decoder reads it as noise, the song stays at
// 0:00 and nothing is heard. Spotify answers so ("error audio key 0 2") when it is asked for keys
// too fast, as when the player goes from playlist to playlist (seen 2026-12-06). The song the
// game had asked for is asked for again a moment later (`retry`); one that came on by itself (the
// next song, one loaded ahead of time) is left to librespot.

/// The first song the player began to load since the game's last load: Some(None) while it is
/// waited for, None when nothing is watched.
static FIRST_LOADED: Mutex<Option<Option<String>>> = Mutex::new(None);
thread_local! {
    /// The song the player is loading on this thread (librespot loads each on a thread of its own).
    static LOADING: RefCell<String> = const { RefCell::new(String::new()) };
}

/// The song in librespot's "Loading <name> with Spotify URI <uri>".
fn loading_uri(text: &str) -> Option<&str> {
    let rest = text.strip_prefix("Loading <")?;
    let at = rest.rfind("> with Spotify URI <")?;
    rest[at + "> with Spotify URI <".len()..].strip_suffix('>')
}

/// For librespot's "Unable to load key, continuing without decryption: <error>": "answered" when
/// Spotify answered the ask for the key with an error ("Service unavailable { audio key error }",
/// after its "error audio key" line), "unanswered" for none (a timeout, the session gone).
fn key_answered(text: &str) -> &'static str {
    if text.ends_with("{ audio key error }") { "answered" } else { "unanswered" }
}

/// The code in librespot's "error audio key <hex> <hex>", its second number: 1 when Spotify refuses
/// the key outright, 2 when it asks for fewer requests.
fn key_error(text: &str) -> Option<u32> {
    let mut numbers = text.strip_prefix("error audio key ")?.split(' ');
    let (_, code) = (u32::from_str_radix(numbers.next()?, 16).ok()?, u32::from_str_radix(numbers.next()?, 16).ok()?);
    numbers.next().is_none().then_some(code)
}

/// When Spotify last refused a key outright (code 1), and when it last answered an ask for one
/// with any other error.
static KEY_ERRORS: Mutex<(Option<std::time::Instant>, Option<std::time::Instant>)> = Mutex::new((None, None));

/// Whether asking again for a song whose key Spotify answered with an error is worth it, by how
/// long ago Spotify last refused a key outright and last gave any other error. A refusal is the
/// same however often it is asked (librespot's issue 1649: the account gets no keys on a device
/// like this), and the song asked for again was only refused again, twice, which held up the
/// game's giving up on the device (spotify_device_policy.h). The error is logged from another
/// thread than the song's load, with no song in it, so which of two songs loading at once it was
/// for is not known: it is asked again when there was any other error lately, as before.
fn worth_asking_again(refused: Option<Duration>, other: Option<Duration>) -> bool {
    !(refused.is_some_and(|ago| ago < Duration::from_secs(2)) && other.is_none_or(|ago| ago > Duration::from_secs(10)))
}

/// This library's own log, told to the game as well.
struct Log;
impl log::Log for Log {
    fn enabled(&self, metadata: &log::Metadata) -> bool {
        // (Not the decoder's warnings: a song read as noise gives hundreds, which used up all the
        // lines the game logs of this library, and nothing after them was seen. 2026-12-06.)
        metadata.level() <= log::Level::Info && !(metadata.target().starts_with("symphonia") && metadata.level() > log::Level::Error)
    }
    fn log(&self, record: &log::Record) {
        if !self.enabled(record.metadata()) {
            return;
        }
        let text = record.args().to_string();
        if let Some(code) = key_error(&text) {
            if let Ok(mut errors) = KEY_ERRORS.lock() {
                if code == 1 { errors.0 = Some(std::time::Instant::now()) } else { errors.1 = Some(std::time::Instant::now()) }
            }
        }
        if let Some(uri) = loading_uri(&text) {
            LOADING.with(|loading| uri.clone_into(&mut loading.borrow_mut()));
            if let Ok(mut first) = FIRST_LOADED.lock() {
                if matches!(*first, Some(None)) {
                    *first = Some(Some(uri.to_string()));
                }
            }
        } else if text.starts_with("Unable to load key") {
            let uri = LOADING.with(|loading| loading.borrow().clone());
            if !uri.is_empty() {
                // Which song this key was for: librespot's own error line names none, and two songs
                // can be loading at once (spotify_device_policy.h pairs the two). Whether Spotify
                // answered with an error (its code is only in that line: librespot does not hand it
                // to the song's load) or no answer came.
                tell(&["NO_KEY", &uri, key_answered(&text)]);
                let (refused, other) = KEY_ERRORS.lock().map(|errors| (errors.0.map(|at| at.elapsed()), errors.1.map(|at| at.elapsed()))).unwrap_or((None, None));
                if key_answered(&text) == "unanswered" || worth_asking_again(refused, other) {
                    if let Some(ask) = ASK.get() {
                        let _ = ask.send(format!("retry {uri}"));
                    }
                }
            }
        }
        tell(&["LOG", &format!("{}: {text}", record.level())]);
    }
    fn flush(&self) {}
}

/// Whether a line asks the player to load something (and so for a song's key). These are taken
/// one at a time, at least `LOAD_GAP` apart, and one is let go when another was asked for while
/// it waited: the player going quickly from playlist to playlist loads only the last, and Spotify
/// is not asked for a key for each one passed by (the game also asks twice for one pick at times).
/// (Only one with what to load in it: one without loads nothing, and lets go of none.)
fn loads(line: &str) -> bool {
    let mut words = line.split_whitespace();
    match words.next() {
        Some("load" | "shuffle") => words.next().is_some(),
        Some("tracks") => words.nth(1).is_some(),
        _ => false,
    }
}
const LOAD_GAP: Duration = Duration::from_millis(1000);
/// How many times a song the game asked for is asked for again when its key was not given.
const MOST_RETRIES: u32 = 2;

/// The sound goes to the game as it comes.
struct GameSink;
impl Sink for GameSink {
    fn write(&mut self, packet: AudioPacket, converter: &mut Converter) -> SinkResult<()> {
        let samples = packet.samples().map_err(|error| SinkError::OnWrite(error.to_string()))?;
        let converted = converter.f64_to_f32(samples);
        if let Some(sound) = SOUND.get() {
            sound(converted.as_ptr(), (converted.len() / 2) as u32);
        }
        Ok(())
    }
}

/// A player event: what it changes of the options and of a load waiting to be given again, then
/// told to the game.
fn heard(event: PlayerEvent, options: &mut Options, retry_at: &mut Option<Instant>, retries: &mut u32) {
    match &event {
        PlayerEvent::ShuffleChanged { shuffle } => options.shuffle = *shuffle,
        PlayerEvent::RepeatChanged { context, track } => {
            options.repeat = *context;
            options.repeat_track = *track;
        }
        PlayerEvent::SessionDisconnected { .. } => *options = Options::default(),
        _ => {}
    }
    // (Played elsewhere now, or stopped: a load waiting to be given again is let go, so the
    // device does not take it back.)
    if matches!(event, PlayerEvent::Stopped { .. } | PlayerEvent::SessionDisconnected { .. }) {
        *retry_at = None;
        *retries = MOST_RETRIES;
    }
    told(event);
}

fn told(event: PlayerEvent) {
    match event {
        PlayerEvent::TrackChanged { audio_item } => {
            let artist = match &audio_item.unique_fields {
                UniqueFields::Track { artists, .. } => artists.first().map(|artist| artist.name.clone()).unwrap_or_default(),
                UniqueFields::Episode { show_name, .. } => show_name.clone(),
                _ => String::new(),
            };
            let cover = audio_item.covers.iter().max_by_key(|cover| cover.width).map(|cover| cover.url.clone()).unwrap_or_default();
            tell(&["TRACK", &audio_item.uri, &artist, &audio_item.name, &cover, &audio_item.duration_ms.to_string()]);
        }
        PlayerEvent::Playing { position_ms, .. } => tell(&["STATE", "playing", &position_ms.to_string()]),
        PlayerEvent::Paused { position_ms, .. } => tell(&["STATE", "paused", &position_ms.to_string()]),
        PlayerEvent::Seeked { position_ms, .. } | PlayerEvent::PositionCorrection { position_ms, .. } => tell(&["AT", &position_ms.to_string()]),
        PlayerEvent::Stopped { .. } => tell(&["STATE", "stopped"]),
        PlayerEvent::SessionConnected { user_name, .. } => tell(&["CONNECTED", &user_name]),
        PlayerEvent::SessionDisconnected { .. } => tell(&["DISCONNECTED"]),
        _ => {}
    }
}

/// A device id kept in a file: forty hexadecimal digits, with nothing else but space around them.
fn kept_id(text: &str) -> Option<&str> {
    let id = text.trim();
    (id.len() == 40 && id.bytes().all(|byte| byte.is_ascii_hexdigit())).then_some(id)
}

/// An id of this device's own: no two alike, and nothing of the computer or the player in it.
fn fresh_id(name: &str) -> String {
    use std::hash::{BuildHasher, Hasher};
    let mut sha = Sha1::new();
    sha.update(name.as_bytes());
    // (Each RandomState is keyed by the system's random numbers.)
    for _ in 0..2 {
        sha.update(std::collections::hash_map::RandomState::new().build_hasher().finish().to_le_bytes());
    }
    sha.update(std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|since| since.as_nanos()).unwrap_or(0).to_le_bytes());
    sha.update(std::process::id().to_le_bytes());
    hex::encode(sha.finalize())
}

/// The id the device goes by with Spotify.
///
/// It was made from the device's name alone, so every player's "ReSkate" had the same one: two
/// games on one network were one device to the Spotify apps there, and a player could not tell
/// (or pick) their own. Now a device paired for the first time gets an id of its own, kept in the
/// cache folder (device-id.txt) with the account. One paired before that (an account is kept, and
/// no id) goes on with the id it was paired under: Spotify may hold the kept account to it, and the
/// player would have to pick the device again. So does one with no folder to keep an id in, or
/// whose id could not be kept (an id used for one run would be lost to the account it paired).
fn device_id(name: &str, folder: Option<&std::path::Path>) -> String {
    let by_name = hex::encode(Sha1::digest(name.as_bytes()));
    let Some(folder) = folder else { return by_name };
    let file = folder.join("device-id.txt");
    if let Some(id) = std::fs::read_to_string(&file).ok().as_deref().and_then(kept_id) {
        return id.to_string();
    }
    if folder.join("credentials.json").exists() {
        return by_name;
    }
    let fresh = fresh_id(name);
    match std::fs::write(&file, &fresh) {
        Ok(()) => fresh,
        Err(_) => by_name,
    }
}

async fn run(name: String, cache_folder: Option<PathBuf>, mut asked: mpsc::UnboundedReceiver<String>) {
    let device_id = device_id(&name, cache_folder.as_deref());
    let mut session_config = SessionConfig::default();
    session_config.device_id = device_id.clone();
    let cache = cache_folder.and_then(|folder| Cache::new(Some(folder.clone()), Some(folder), None::<PathBuf>, None).ok());

    // In Spotify's list of devices on this network: picking it there hands over the account.
    let mut discovery = match Discovery::builder(device_id, session_config.client_id.clone()).name(name.clone()).device_type(DeviceType::Computer).launch() {
        Ok(discovery) => {
            tell(&["READY"]);
            Some(discovery)
        }
        Err(error) => {
            log::error!("the device could not be put in Spotify's list: {error}");
            None
        }
    };

    let mut credentials: Option<Credentials> = cache.as_ref().and_then(|cache| cache.credentials());
    // Shuffle and repeat as the player last set them in Spotify while the device was the one
    // playing (as it was told): what the game loads keeps them. (Loading with none turned both
    // off.) The device no longer the one playing, they are off again: what the player sets
    // elsewhere is not told to it.
    let mut options = Options::default();
    // Tries in a row that could not reach Spotify with the account (the wait grows with them).
    let mut unreachable: u32 = 0;
    loop {
        // Until there is an account: one kept from before, or one handed over now.
        let account = match credentials.take() {
            Some(account) => account,
            None => loop {
                tokio::select! {
                    found = async { match discovery.as_mut() { Some(discovery) => discovery.next().await, None => std::future::pending().await } } => {
                        if let Some(account) = found { break account; }
                    }
                    line = asked.recv() => match line.as_deref() {
                        Some("quit") | None => return,
                        _ => {}
                    },
                }
            },
        };

        let session = Session::new(session_config.clone(), cache.clone());
        let mixer: Arc<dyn Mixer> = match SoftMixer::open(MixerConfig::default()) {
            Ok(mixer) => Arc::new(mixer),
            Err(error) => {
                log::error!("no mixer: {error}");
                return;
            }
        };
        let player_config = PlayerConfig { bitrate: Bitrate::Bitrate320, ..PlayerConfig::default() };
        let player = Player::new(player_config, session.clone(), mixer.get_soft_volume(), || Box::new(GameSink));
        let mut events = player.get_player_event_channel();
        let connect_config = ConnectConfig { name: name.clone(), device_type: DeviceType::Computer, initial_volume: u16::MAX, ..ConnectConfig::default() };
        let kept = account.clone();
        let (spirc, task) = match Spirc::new(connect_config, session.clone(), account, player.clone(), mixer).await {
            Ok(made) => made,
            Err(error) => {
                log::error!("Spotify did not take the account: {error}");
                tell(&["DISCONNECTED"]);
                let wait = match error.kind {
                    // (An account Spotify refuses, or one not Premium: it is asked for anew.)
                    ErrorKind::Unauthenticated | ErrorKind::PermissionDenied | ErrorKind::InvalidArgument => {
                        unreachable = 0;
                        Duration::from_secs(3)
                    }
                    // Spotify could not be reached (the connection was down, its service did not
                    // answer): the same account is tried again, waiting longer each time. It used
                    // to be dropped here, and the device then waited to be picked in Spotify's
                    // own app: a game started while the connection was down played no Spotify
                    // until it was restarted (2026-10-15).
                    _ => {
                        credentials = Some(kept);
                        unreachable = unreachable.saturating_add(1);
                        let seconds = (3u64 << unreachable.saturating_sub(1).min(5)).min(60);
                        log::warn!("Spotify could not be reached; trying the account again in {seconds} s");
                        Duration::from_secs(seconds)
                    }
                };
                tokio::select! {
                    _ = tokio::time::sleep(wait) => {}
                    line = asked.recv() => if matches!(line.as_deref(), Some("quit") | None) { return; },
                }
                continue;
            }
        };
        unreachable = 0;
        // (With the account taken, the device is the player's to use.)
        tell(&["CONNECTED", &session.username()]);
        // The session's own work is a task of its own, not one this loop waits on: when it hung
        // (seen 2026-12-06, after quick picks and a key Spotify did not give), this loop hung with
        // it, the game's asks were never taken, and the device could not be picked again in
        // Spotify's app until the game was restarted. Now one that does not end when it is told to
        // (another account handed over, or the same one picked again) is let go after a few seconds,
        // and a new session is made.
        let mut task = tokio::spawn(task);
        let mut ending: Option<Instant> = None;
        // Asks taken from the channel while a load waited its turn (see `loads`).
        let mut waiting: VecDeque<String> = VecDeque::new();
        // The last load the player was given, when, how many times it was given again, and when it
        // is to be given again (a key not given: see `Log`).
        let mut last_load: Option<String> = None;
        let mut last_load_at: Option<Instant> = None;
        let mut retries: u32 = 0;
        let mut retry_at: Option<Instant> = None;
        let mut retrying = false;

        loop {
            let retry_wake = retry_at;
            // (Ten seconds: a session that ends as it should tells Spotify twice first, with no
            // time limit of librespot's own on either.)
            let end_wake = ending.map(|at| at + Duration::from_secs(10));
            let line = match waiting.pop_front() {
                Some(line) => line,
                None => tokio::select! {
                    _ = &mut task => {
                        tell(&["DISCONNECTED"]);
                        options = Options::default();
                        // (The connection to Spotify ended under it: the account is taken up again,
                        // as kept since it was given, rather than waiting to be picked in Spotify's app.)
                        if credentials.is_none() {
                            credentials = cache.as_ref().and_then(|cache| cache.credentials()).or_else(|| Some(kept.clone()));
                            tokio::select! {
                                _ = tokio::time::sleep(Duration::from_secs(3)) => {}
                                line = asked.recv() => if matches!(line.as_deref(), Some("quit") | None) { return; },
                            }
                        }
                        break;
                    }
                    _ = sleep_until(end_wake) => {
                        log::warn!("the Spotify session did not end when it was told to; it is let go and a new one is made");
                        tell(&["DISCONNECTED"]);
                        options = Options::default();
                        break;
                    }
                    event = events.recv() => match event {
                        Some(event) => {
                            heard(event, &mut options, &mut retry_at, &mut retries);
                            continue;
                        }
                        None => break,
                    },
                    found = async { match discovery.as_mut() { Some(discovery) => discovery.next().await, None => std::future::pending().await } } => {
                        // Another account was handed over (or the same one, picked again): this
                        // session is let go of.
                        if let Some(account) = found {
                            credentials = Some(account);
                            let _ = spirc.shutdown();
                            ending.get_or_insert_with(Instant::now);
                        }
                        continue;
                    }
                    _ = sleep_until(retry_wake) => {
                        retry_at = None;
                        match last_load.clone() {
                            Some(line) => {
                                retrying = true;
                                line
                            }
                            None => continue,
                        }
                    }
                    line = asked.recv() => match line {
                        Some(line) => line,
                        None => return,
                    },
                },
            };

            if loads(&line) {
                // (A load given again keeps its count; any other is new.)
                if !std::mem::take(&mut retrying) {
                    retries = 0;
                    retry_at = None;
                }
                // (Loading is for the device that is playing: this is made it first, and given a
                // moment.)
                let _ = spirc.activate();
                let mut until = Instant::now() + Duration::from_millis(400);
                if let Some(at) = last_load_at {
                    until = until.max(at + LOAD_GAP);
                }
                // (The player's events are told as they come while it waits, not held up to 1.4 s.)
                let gap = tokio::time::sleep_until(until);
                tokio::pin!(gap);
                loop {
                    tokio::select! {
                        _ = &mut gap => break,
                        event = events.recv() => match event {
                            Some(event) => heard(event, &mut options, &mut retry_at, &mut retries),
                            None => break,
                        },
                    }
                }
                while let Ok(more) = asked.try_recv() {
                    waiting.push_back(more);
                }
                if waiting.iter().any(|later| loads(later) || later == "quit") {
                    log::info!("a load is let go: another was asked for since");
                    continue;
                }
                last_load = Some(line.clone());
                last_load_at = Some(Instant::now());
                if let Ok(mut first) = FIRST_LOADED.lock() {
                    *first = Some(None);
                }
            }

            let mut words = line.split_whitespace();
            // (The player moved on from the song that was not given its key, or paused: it is not
            // given again over that.)
            if matches!(line.split_whitespace().next(), Some("next" | "prev" | "pause" | "transfer")) {
                retry_at = None;
                retries = MOST_RETRIES;
            }
            let result = match words.next() {
                Some("activate") => spirc.activate(),
                // (Ignored, with a warning in the log, when the device is already the one playing.)
                Some("transfer") => spirc.transfer(None),
                Some("play") => spirc.play(),
                Some("pause") => spirc.pause(),
                Some("next") => spirc.next(),
                Some("prev") => spirc.prev(),
                Some("load") => match words.next() {
                    Some(context) => {
                        let playing_track = words.next().map(|track| PlayingTrack::Uri(track.to_string()));
                        spirc.load(LoadRequest::from_context_uri(context.to_string(), LoadRequestOptions { start_playing: true, seek_to: 0, context_options: unshuffled(&options), playing_track }))
                            .and_then(|()| shuffle_after(&spirc, &options))
                    }
                    None => Ok(()),
                },
                Some("shuffle") => match words.next() {
                    Some(context) => {
                        let context_options = Some(LoadContextOptions::Options(Options { shuffle: true, repeat: true, repeat_track: false }));
                        spirc.load(LoadRequest::from_context_uri(context.to_string(), LoadRequestOptions { start_playing: true, seek_to: 0, context_options, playing_track: None }))
                    }
                    None => Ok(()),
                },
                Some("tracks") => {
                    let index = words.next().and_then(|index| index.parse::<u32>().ok()).unwrap_or(0);
                    let tracks: Vec<String> = words.map(str::to_string).collect();
                    if tracks.is_empty() {
                        Ok(())
                    } else {
                        spirc.load(LoadRequest::from_tracks(tracks, LoadRequestOptions { start_playing: true, seek_to: 0, context_options: unshuffled(&options), playing_track: Some(PlayingTrack::Index(index)) }))
                            .and_then(|()| shuffle_after(&spirc, &options))
                    }
                }
                // The key of a song the player was loading was not given (see `Log`): when it is the
                // first song the game's last load brought on, that load is given again in a moment,
                // twice at the most.
                Some("retry") => {
                    let first = FIRST_LOADED.lock().ok().and_then(|first| first.clone().flatten());
                    let recent = last_load_at.is_some_and(|at| at.elapsed() < Duration::from_secs(20));
                    if words.next().is_some_and(|uri| first.as_deref() == Some(uri)) && recent && last_load.is_some() && retries < MOST_RETRIES {
                        retries += 1;
                        let seconds = 3 * u64::from(retries);
                        log::warn!("Spotify did not give the key to the song just loaded; it is asked for again in {seconds} s");
                        retry_at = Some(Instant::now() + Duration::from_secs(seconds));
                    }
                    Ok(())
                }
                Some("quit") => {
                    // (A moment for the session to end as it should, which tells Spotify the device
                    // is gone: left at once, its work was dropped with this, and Spotify was left to
                    // find the device gone by itself.)
                    if spirc.shutdown().is_ok() {
                        let _ = tokio::time::timeout(Duration::from_secs(3), &mut task).await;
                    }
                    return;
                }
                _ => Ok(()),
            };
            if let Err(error) = result {
                log::warn!("'{line}' was not done: {error}");
            }
        }
        // The session that is over is let go of without holding this loop up. One whose task has not
        // ended (it hung, or its player went) is stopped and its connections closed: its task's end
        // would have closed them, and they keep each other (and the device's place in Spotify) up
        // until then. The player last, once the task (which holds it too) is gone, and on a thread
        // of its own: it waits for its threads to end, and one still loading a song can take long.
        let ended = task.is_finished();
        if !ended {
            task.abort();
        }
        let old_session = session.clone();
        tokio::spawn(async move {
            if !ended {
                old_session.shutdown();
                let _ = tokio::time::timeout(Duration::from_secs(5), old_session.dealer().close()).await;
                let _ = tokio::time::timeout(Duration::from_secs(10), task).await;
            }
            let _ = std::thread::Builder::new().name("ReSkate Spotify player end".to_string()).spawn(move || drop(player));
        });
    }
}

/// Until `at`, or for ever when there is none.
async fn sleep_until(at: Option<Instant>) {
    match at {
        Some(at) => tokio::time::sleep_until(at).await,
        None => std::future::pending().await,
    }
}

// The game's loads keep the player's repeat, and are shuffled after, as a tap on shuffle in
// Spotify does. (A load with shuffle on leaves what comes next empty until all the playlist's
// pages have come, and a shuffled song that ended stopped Spotify. Seen 2026-12-06.)
fn unshuffled(options: &Options) -> Option<LoadContextOptions> {
    Some(LoadContextOptions::Options(Options { shuffle: false, ..options.clone() }))
}

fn shuffle_after(spirc: &Spirc, options: &Options) -> Result<(), librespot_core::Error> {
    if options.shuffle { spirc.shuffle(true) } else { Ok(()) }
}

fn text(pointer: *const c_char) -> Option<String> {
    if pointer.is_null() {
        return None;
    }
    // SAFETY: the game passes a string that ends in a zero and outlives the call.
    unsafe { CStr::from_ptr(pointer) }.to_str().ok().map(str::to_string)
}

/// Starts the device, once, on threads of its own. `name` is what it is called in Spotify,
/// `cache` the folder the account is kept in (may be null). Returns 1 when it was started.
#[no_mangle]
pub extern "C" fn reskate_spotify_start(name: *const c_char, cache: *const c_char, sound: Sound, told: Told) -> i32 {
    let (ask, asked) = mpsc::unbounded_channel::<String>();
    if ASK.set(ask).is_err() {
        return 0;
    }
    let _ = SOUND.set(sound);
    let _ = TOLD.set(told);
    let _ = log::set_logger(&Log).map(|()| log::set_max_level(log::LevelFilter::Info));
    let name = text(name).unwrap_or_else(|| "ReSkate".to_string());
    let cache = text(cache).map(PathBuf::from);
    let started = std::thread::Builder::new().name("ReSkate Spotify".to_string()).spawn(move || {
        // (Nothing that goes wrong here is to take the game with it.)
        let outcome = catch_unwind(AssertUnwindSafe(|| match tokio::runtime::Builder::new_multi_thread().worker_threads(4).enable_all().build() {
            Ok(runtime) => runtime.block_on(run(name, cache, asked)),
            Err(error) => log::error!("no runtime: {error}"),
        }));
        if outcome.is_err() {
            tell(&["LOG", "ERROR: the Spotify device stopped on a fault of its own"]);
        }
        tell(&["ENDED"]);
    });
    i32::from(started.is_ok())
}

/// Asks the device for something (see the top of this file).
#[no_mangle]
pub extern "C" fn reskate_spotify_ask(line: *const c_char) {
    if let (Some(ask), Some(line)) = (ASK.get(), text(line)) {
        let _ = ask.send(line.trim().to_string());
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_song_in_librespots_loading_line() {
        assert_eq!(loading_uri("Loading <Hello Juliet> with Spotify URI <spotify:track:0miNQiJqyO5CIZbyLTHO7J>"), Some("spotify:track:0miNQiJqyO5CIZbyLTHO7J"));
        // (A name with the same words in it.)
        assert_eq!(loading_uri("Loading <a> with Spotify URI <b>> with Spotify URI <spotify:track:x>"), Some("spotify:track:x"));
        assert_eq!(loading_uri("<Hello Juliet> (128948 ms) loaded"), None);
        assert_eq!(loading_uri("Loading <Hello Juliet>"), None);
    }

    #[test]
    fn whether_spotify_answered_the_ask_for_a_key() {
        // (librespot-core 0.8's error.rs and audio_key.rs: Error::unavailable(AudioKeyError::AesKey),
        // and the timeout.)
        assert_eq!(key_answered("Unable to load key, continuing without decryption: Service unavailable { audio key error }"), "answered");
        assert_eq!(key_answered("Unable to load key, continuing without decryption: Aborted { audio key response timeout }"), "unanswered");
        assert_eq!(key_answered("Unable to load key, continuing without decryption: Aborted { other end of channel disconnected }"), "unanswered");
    }

    #[test]
    fn the_code_of_a_key_error() {
        assert_eq!(key_error("error audio key 0 1"), Some(1));
        assert_eq!(key_error("error audio key 0 2"), Some(2));
        assert_eq!(key_error("error audio key 0 1f"), Some(0x1f));
        assert_eq!(key_error("error audio key 0"), None);
        assert_eq!(key_error("error audio key 0 1 2"), None);
        assert_eq!(key_error("error audio key x 1"), None);
        assert_eq!(key_error("Unable to load key, continuing without decryption: Service unavailable { audio key error }"), None);
    }

    #[test]
    fn a_refused_song_is_not_asked_for_again() {
        let ago = |seconds| Some(Duration::from_millis(seconds));
        // (Refused just now, and nothing else lately.)
        assert!(!worth_asking_again(ago(5), None));
        assert!(!worth_asking_again(ago(5), ago(60_000)));
        // (Spotify asked for fewer requests: that goes away, as before.)
        assert!(worth_asking_again(None, ago(5)));
        assert!(worth_asking_again(None, None));
        // (Both lately: which the song's own was is not known.)
        assert!(worth_asking_again(ago(5), ago(3_000)));
        // (A refusal from a while ago is not this song's.)
        assert!(worth_asking_again(ago(30_000), None));
    }

    #[test]
    fn the_device_id() {
        let by_name = hex::encode(Sha1::digest(b"ReSkate"));
        assert_eq!(device_id("ReSkate", None), by_name, "no folder to keep one in: the name's");
        assert_eq!(kept_id(" 0123456789abcdefABCDEF0123456789abcdef01\r\n"), Some("0123456789abcdefABCDEF0123456789abcdef01"));
        assert_eq!(kept_id("0123456789abcdef"), None);
        assert_eq!(kept_id("0123456789abcdefghij0123456789abcdefghij"), None);
        assert_ne!(fresh_id("ReSkate"), fresh_id("ReSkate"));
        assert_eq!(fresh_id("ReSkate").len(), 40);

        let folder = std::env::temp_dir().join(format!("reskate-spotify-test-{}", fresh_id("test")));
        std::fs::create_dir_all(&folder).unwrap();
        // Paired before ids were kept (an account, and no id): the id it was paired under, and none is kept.
        std::fs::write(folder.join("credentials.json"), "{}").unwrap();
        assert_eq!(device_id("ReSkate", Some(&folder)), by_name);
        assert!(!folder.join("device-id.txt").exists());
        // Paired for the first time: an id of its own, the same at every start after, account or not.
        std::fs::remove_file(folder.join("credentials.json")).unwrap();
        let own = device_id("ReSkate", Some(&folder));
        assert_ne!(own, by_name);
        assert_eq!(kept_id(&own), Some(own.as_str()));
        assert_eq!(device_id("ReSkate", Some(&folder)), own);
        std::fs::write(folder.join("credentials.json"), "{}").unwrap();
        assert_eq!(device_id("ReSkate", Some(&folder)), own);
        // An id file that is not one, beside an account: the name's, as for one paired before.
        std::fs::write(folder.join("device-id.txt"), "not an id").unwrap();
        assert_eq!(device_id("ReSkate", Some(&folder)), by_name);
        // An id that cannot be kept (no such folder): the name's, not one lost with the run.
        assert_eq!(device_id("ReSkate", Some(&folder.join("missing"))), by_name);
        std::fs::remove_dir_all(&folder).unwrap();
    }

    #[test]
    fn which_asks_load() {
        assert!(loads("load spotify:playlist:abc spotify:track:def"));
        assert!(loads("shuffle spotify:user:x:collection"));
        assert!(loads("tracks 0 spotify:track:a spotify:track:b"));
        for other in ["play", "pause", "next", "prev", "activate", "transfer", "quit", "retry spotify:track:a", "loading", "", "load", "shuffle", "tracks 0", "tracks"] {
            assert!(!loads(other), "{other}");
        }
    }
}
