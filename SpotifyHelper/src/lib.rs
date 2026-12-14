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

/// The device Spotify holds to be the one playing, as librespot last said in the session there is
/// now: None until it has, empty when Spotify holds none. (The player's events tell of this
/// device alone; which other one the playing went to, or stayed on, is only in librespot's log:
/// `active_device`.) For leaving the playing where the player took it (see `TakeBack`).
static ACTIVE_DEVICE: Mutex<Option<String>> = Mutex::new(None);
/// Where librespot says it (librespot-connect 0.8.0's spirc.rs), in part only in its debug lines.
const SPIRC: &str = "librespot_connect::spirc";

/// The device Spotify holds to be the one playing, in a line of librespot's: its "active device
/// is <id> with session <id>" (as a session connects, when Spotify holds one or has what another
/// session played), its "cluster update: <reason> from <ids>, active device: <id>" (each change
/// Spotify tells of), and the two it says as a session connects when Spotify holds none.
fn active_device(text: &str) -> Option<&str> {
    if let Some(rest) = text.strip_prefix("active device is <") {
        return rest.split_once("> with session <").map(|(device, _)| device);
    }
    if text == "got empty transfer state, do nothing" || text.starts_with("trying to take over control automatically") {
        return Some("");
    }
    text.strip_prefix("cluster update: ")?.rsplit_once(", active device: ").map(|(_, device)| device)
}
/// Whether Spotify holds another device than this one (`own`) to be the one playing.
fn held_elsewhere(active: Option<&str>, own: &str) -> bool {
    active.is_some_and(|device| !device.is_empty() && device != own)
}
fn active_now() -> Option<String> {
    ACTIVE_DEVICE.lock().ok().and_then(|active| active.clone())
}
/// When Spotify last passed on to the device a pause asked of it from another one (the player's
/// Spotify app, their phone), with nothing that asks for music passed on since
/// (`pause_standing`). The player's events do not tell it apart from a song that came
/// back paused as Spotify had it: both are a `Paused` after the load, with no `Playing` before.
/// Only librespot's log says that it was asked (`pause_asked`). What the game asks is not said
/// there: that comes through this library's own line, and lets go by itself.
static PAUSE_ASKED: Mutex<Option<Instant>> = Mutex::new(None);
/// librespot's line for a pause that Spotify passed on (librespot-connect 0.8.0's
/// handle_connect_state_request, with librespot-core's name for the request).
fn pause_asked(text: &str) -> bool {
    text.starts_with("handling: 'endpoint: pause' from ")
}
/// Its lines for what Spotify passed on that asks for music: a resume, or something to play.
/// One of those after a pause takes the pause's place as the last the player asked from
/// another device, though the song has not been said to play yet. (Not a skip: librespot
/// leaves a paused song's next one paused.)
fn music_asked(text: &str) -> bool {
    ["resume", "play"].iter().any(|endpoint| text.strip_prefix("handling: 'endpoint: ").and_then(|rest| rest.strip_prefix(endpoint)).is_some_and(|rest| rest.starts_with("' from ")))
}
/// When a pause was last asked from another device and still stands (`PAUSE_ASKED`), after a
/// line of librespot's at `now`: then for a pause, none once music is asked for, as it was for
/// any other line.
fn pause_standing(asked: Option<Instant>, text: &str, now: Instant) -> Option<Instant> {
    if pause_asked(text) {
        Some(now)
    } else if music_asked(text) {
        None
    } else {
        asked
    }
}
/// Whether a pause was asked of the device from another one (`paused`: when, `PAUSE_ASKED`)
/// since the playing that is being taken back was lost (`lost`: when, `Lost::at`; None when
/// nothing is being taken back). One asked since then is of the song that is coming back,
/// in whichever session since it was asked: counted from when this session asked the playing
/// back, one asked in the session before, which ended before its own steps were done, was not
/// known of in the next (the third review of 2026-12-12).
fn paused_after(paused: Option<Instant>, lost: Option<Instant>) -> bool {
    matches!((paused, lost), (Some(paused), Some(lost)) if paused >= lost)
}
fn pause_asked_at() -> Option<Instant> {
    PAUSE_ASKED.lock().ok().and_then(|paused| *paused)
}
/// Whether a pause was asked of the device from another one (`paused`: when, `PAUSE_ASKED`)
/// after the song on it last began to play (`played`: when, `Sounding::played_at`), in the
/// order this library heard the two. The device says that it has paused a moment after the
/// pause is asked of it: a connection that ended in that moment left a song that counted as
/// playing, and the pause was played over in the next session (the fourth review of
/// 2026-12-12). A song that began to play after the pause was asked is the player playing it
/// again, and is not held back by it.
fn paused_since(paused: Option<Instant>, played: Option<Instant>) -> bool {
    matches!((paused, played), (Some(paused), Some(played)) if paused >= played)
}

/// This library's own log, told to the game as well.
struct Log;
impl log::Log for Log {
    fn enabled(&self, metadata: &log::Metadata) -> bool {
        // (Not the decoder's warnings: a song read as noise gives hundreds, which used up all the
        // lines the game logs of this library, and nothing after them was seen. 2026-12-06.)
        // (Of librespot's debug lines, only those that say which device is the one playing, and
        // that a pause was asked from another: read below, and not told to the game.)
        (metadata.level() <= log::Level::Info || (metadata.level() == log::Level::Debug && metadata.target() == SPIRC))
            && !(metadata.target().starts_with("symphonia") && metadata.level() > log::Level::Error)
    }
    fn log(&self, record: &log::Record) {
        if !self.enabled(record.metadata()) {
            return;
        }
        let text = record.args().to_string();
        if record.target() == SPIRC {
            if let Some(device) = active_device(&text) {
                if let Ok(mut active) = ACTIVE_DEVICE.lock() {
                    *active = Some(device.to_string());
                }
            }
            if let Ok(mut paused) = PAUSE_ASKED.lock() {
                *paused = pause_standing(*paused, &text, Instant::now());
            }
        }
        if record.level() > log::Level::Info {
            return;
        }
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

/// What librespot's player last said of the song on the device: for taking the playing back when
/// the connection to Spotify ends under a session (see `run`).
#[derive(Default)]
struct Sounding {
    /// A song is playing.
    on: bool,
    /// The song that is playing, or was last.
    song: Option<String>,
    /// When a song last began to play (`paused_since`).
    played_at: Option<Instant>,
    /// That song has run out, and the one after it is not playing yet.
    ran_out: bool,
    /// A song to come could not be loaded while that one played. That by itself loses nothing:
    /// Spotify does not have every song for every account, and librespot goes on past one. (It
    /// used to count as the connection's doing at once, and a song the player then paused was
    /// played again when the session ended within two minutes: the review, 2026-12-12.)
    ahead: bool,
    /// The song that was playing could not be gone on with, or ran out with the songs after it
    /// not to be loaded. What stops the playing then is the connection's doing, not the player's:
    /// with Spotify out of reach, librespot goes through the songs to come, loads none of them,
    /// and stops.
    failing: bool,
    /// When the song that was playing stopped (not when the player paused it), and whether over
    /// songs that could not be loaded.
    stopped: Option<(Instant, bool)>,
    /// The song last loaded.
    track: Option<String>,
    /// Shuffle and repeat as the player last set them. (Kept through the session's end, which
    /// `run`'s own are not.)
    options: Options,
}
impl Sounding {
    fn plays(&mut self, song: Option<String>, now: Instant) {
        // (What could not be loaded ahead of another song is not this one's to answer for.)
        if self.song != song {
            self.ahead = false;
        }
        self.song = song;
        self.played_at = Some(now);
        self.on = true;
        self.ran_out = false;
        self.failing = false;
        self.stopped = None;
    }
    /// The song that was playing ran out.
    fn runs_out(&mut self, song: Option<&str>) {
        if self.on && song == self.song.as_deref() {
            self.ran_out = true;
            self.failing |= self.ahead;
        }
    }
    /// A song could not be loaded: the one that was playing, the one to go on with once that ran
    /// out, or (neither of those) one loaded ahead of time.
    fn fails(&mut self, song: Option<&str>, now: Instant) {
        if self.on {
            if self.ran_out || (song.is_some() && song == self.song.as_deref()) {
                self.failing = true;
            } else {
                self.ahead = true;
            }
        } else if let Some((at, failing)) = self.stopped.as_mut() {
            // (The stop came first.)
            if now.saturating_duration_since(*at) < STOPPED_BY_THE_END {
                *failing = true;
            }
        }
    }
    /// The player paused it, in the game or in Spotify: theirs to play again, whatever could not
    /// be loaded before. (librespot pauses nothing by itself, but for a session it is ending.)
    fn pauses(&mut self) {
        self.on = false;
        self.ran_out = false;
        self.failing = false;
        self.stopped = None;
    }
    fn stops(&mut self, now: Instant) {
        self.ran_out = false;
        if std::mem::take(&mut self.on) {
            self.stopped = Some((now, std::mem::take(&mut self.failing)));
        }
    }
    /// The playing went to another device: the player's doing, and none of it is this one's.
    fn leaves(&mut self) {
        self.pauses();
        self.ahead = false;
    }
    fn heard(&mut self, event: &PlayerEvent) {
        match event {
            PlayerEvent::Playing { track_id, .. } => self.plays(track_id.to_uri().ok(), Instant::now()),
            PlayerEvent::Paused { .. } => self.pauses(),
            PlayerEvent::Stopped { .. } => self.stops(Instant::now()),
            PlayerEvent::EndOfTrack { track_id, .. } => self.runs_out(track_id.to_uri().ok().as_deref()),
            PlayerEvent::Unavailable { track_id, .. } => self.fails(track_id.to_uri().ok().as_deref(), Instant::now()),
            PlayerEvent::TrackChanged { audio_item } => self.track = Some(audio_item.uri.clone()),
            PlayerEvent::ShuffleChanged { shuffle } => self.options.shuffle = *shuffle,
            PlayerEvent::RepeatChanged { context, track } => {
                self.options.repeat = *context;
                self.options.repeat_track = *track;
            }
            _ => {}
        }
    }
    /// Whether a song was playing when the session ended, at `now`: one that stopped only a
    /// moment before was stopped by that end, and one that stopped over songs that could not be
    /// loaded by the connection that was already gone. One the player paused was not playing.
    fn was_on(&self, now: Instant) -> bool {
        self.on || self.stopped.is_some_and(|(at, failing)| now.saturating_duration_since(at) < if failing { LOST_BY_THE_END } else { STOPPED_BY_THE_END })
    }
}
/// A song that stopped no longer before the session's end than this was stopped by that end.
const STOPPED_BY_THE_END: Duration = Duration::from_secs(5);
/// And one that stopped over songs that could not be loaded, no longer before it than this.
/// (librespot gives a connection up after 80 s with no word from Spotify, and is a while ending
/// the session after that.)
const LOST_BY_THE_END: Duration = Duration::from_secs(120);
/// The playing is taken back when the account is on the device again within this long of the
/// session's end: later, the player has gone on some other way.
const TAKE_BACK_WITHIN: Duration = Duration::from_secs(120);
/// How long after the account is on again the first step is taken, and how long each of the
/// others after the one before it.
const TAKE_BACK_AFTER: Duration = Duration::from_secs(1);
const PLAY_AFTER_TAKE_BACK: Duration = Duration::from_secs(4);
const RELOAD_AFTER_PLAY: Duration = Duration::from_secs(4);
const SEEN_AFTER_RELOAD: Duration = Duration::from_secs(10);
/// Which device Spotify holds to be the one playing is said as the session connects
/// (`active_device`). A step whose time comes before that is put off by so much, and what was to
/// be taken back is let go when it is still not said so long after the account is on again:
/// what is asked of a session that has not connected is done once it has, whatever the player
/// did meanwhile.
const ACTIVE_LOOKED_FOR_EVERY: Duration = Duration::from_millis(500);
const ACTIVE_KNOWN_WITHIN: Duration = Duration::from_secs(30);
/// The steps of taking the playing back in the new session, in turn. All of them are let go
/// when a song plays (it is back: what the player does with it from then on is theirs, a pause
/// too), when the playing has gone to another device, when the game asks anything of the
/// device or says the player has gone on (`lets_go`), and when a pause is asked of the device
/// from another one after the playing was lost: the song that came is the player's to
/// play again, though it has not played yet. (A pause made in Spotify while that song was
/// still loading got a play four seconds later: the review of 2026-12-12. A song that comes
/// back paused with no pause asked is as Spotify had it for a device whose connection had
/// dropped, and is still asked to play.)
#[derive(Clone, Copy)]
enum TakeBack {
    /// Spotify is asked to move what it holds to be playing to the device.
    Transfer,
    /// The device is asked to play what came.
    Play,
    /// Spotify did not hand it back: what the game last loaded is loaded again.
    Reload,
    /// Nothing is asked: that it did not come back is for the log.
    Seen,
}
/// What a step comes to when its time has come.
#[derive(Debug, PartialEq)]
enum Step {
    /// A song plays: there is nothing left to take back.
    Back,
    /// The player paused what was coming back, from another device.
    Paused,
    /// Spotify holds another device to be the one playing: the player took it there (they
    /// picked that device in Spotify, or played on it while this one's connection was down).
    Elsewhere,
    /// Which device that is has not been said yet: looked for again in a moment.
    Wait,
    /// Nor will it be.
    Unknown,
    /// The step is taken.
    Go,
}
/// `playing`: a song plays on the device. `paused`: a pause was asked of it from another device
/// since the playing was lost (`paused_after`). `active`: the device Spotify holds to be
/// the one playing (`ACTIVE_DEVICE`); `own`: this one. `connected`: how long the account has
/// been on.
fn step(playing: bool, paused: bool, active: Option<&str>, own: &str, connected: Duration) -> Step {
    if playing {
        Step::Back
    } else if paused {
        Step::Paused
    } else if held_elsewhere(active, own) {
        Step::Elsewhere
    } else if active.is_some() {
        Step::Go
    } else if connected < ACTIVE_KNOWN_WITHIN {
        Step::Wait
    } else {
        Step::Unknown
    }
}
/// What a session leaves for the next one to take back when the connection to Spotify ends
/// under it.
#[derive(Debug, PartialEq)]
enum Left {
    /// Another device is the one playing: nothing.
    Elsewhere,
    /// A song was playing: that one.
    Playing,
    /// A song was playing still, and a pause had been asked of the device from another one
    /// since it began to (`paused_since`): nothing. The pause is the last the player asked,
    /// though the device had not yet said that the song paused.
    PauseAsked,
    /// What the session before left was still being taken back: that, again.
    Pending,
    /// It was, and a pause was asked of the device from another one since the playing was
    /// lost: nothing. The player paused the song that was coming, and it is theirs to play
    /// again. (It was carried to the next session all the same: a connection that ended twice
    /// in a few seconds played the song the player had paused. The third review of 2026-12-12.)
    Paused,
    /// No song was playing: nothing.
    Nothing,
}
/// `elsewhere`: Spotify holds another device to be the one playing. `was_on`: a song was
/// playing (`Sounding::was_on`). `pause_asked`: a pause was asked from another device since
/// that song began to play (`paused_since`). `pending`: a step of taking the playing back was
/// still to come. `paused`: as for `step`.
fn left_by(elsewhere: bool, was_on: bool, pause_asked: bool, pending: bool, paused: bool) -> Left {
    if elsewhere {
        Left::Elsewhere
    } else if was_on {
        if pause_asked {
            Left::PauseAsked
        } else {
            Left::Playing
        }
    } else if !pending {
        Left::Nothing
    } else if paused {
        Left::Paused
    } else {
        Left::Pending
    }
}
/// Whether a line the game asks of the device when no session is there to do it tells that the
/// player has gone on by themselves, so that nothing is taken back for them once one is: all of
/// them (a pause, a pick, the game's "let-go": spotify_device.cpp) but this library's own.
fn lets_go(line: &str) -> bool {
    !line.starts_with("retry") && line != "quit"
}
/// What a session that ended under it while a song was playing leaves for the next one to take
/// the playing back with.
struct Lost {
    at: Instant,
    /// The game's last load in that session, the song last loaded, and shuffle and repeat as
    /// they were: for loading it again when Spotify does not hand the playing back. (What the
    /// player started from Spotify's own app since that load is not known here: only Spotify's
    /// handing back brings that.)
    load: Option<String>,
    track: Option<String>,
    options: Options,
}
/// A line the game asked of the device between sessions, when what the last one was playing is
/// kept to be taken back (`lost`): let go when the line says the player has gone on (`lets_go`).
fn asked_between(line: &str, lost: &mut Option<Lost>) {
    if lets_go(line) && lost.take().is_some() {
        log::info!("the game asked '{}' of the device while it had no connection to Spotify: the player has gone on by themselves, and nothing is taken back", line.split_whitespace().next().unwrap_or_default());
    }
}
/// A player event, for the playing that is to be taken back: whether it is let go for it. A song
/// plays: it is back, and what the player does with it from here on is theirs. The device is
/// no longer the one playing and Spotify holds another to be: the player took it there.
fn settles(event: &PlayerEvent, sounding: &mut Sounding, own: &str) -> bool {
    sounding.heard(event);
    match event {
        PlayerEvent::Playing { .. } => true,
        PlayerEvent::SessionDisconnected { .. } if held_elsewhere(active_now().as_deref(), own) => {
            sounding.leaves();
            true
        }
        _ => false,
    }
}
/// The game's load, to be given again at the song that was playing (`track`, when it is known):
/// a playlist at that song, a list of songs from that one on. Anything else as it was: a
/// shuffled start (the plain station's Liked Songs, in no order) is shuffled anew, with repeat
/// on as it sets it, and is not at the song that was playing.
fn load_again(load: &str, track: Option<&str>) -> String {
    let mut words = load.split_whitespace();
    match (words.next(), track) {
        (Some("load"), Some(track)) => match words.next() {
            Some(context) => format!("load {context} {track}"),
            None => load.to_string(),
        },
        (Some("tracks"), Some(track)) => {
            let tracks: Vec<&str> = words.skip(1).collect();
            match tracks.iter().position(|uri| *uri == track) {
                Some(index) => format!("tracks {index} {}", tracks.join(" ")),
                None => load.to_string(),
            }
        }
        _ => load.to_string(),
    }
}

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
    // When the connection to Spotify ended under a session that was playing a song (Spotify's
    // side closed it, or the network went for a moment). The account is taken up again by itself,
    // below, and the new session was then a device nothing played on: Spotify still held the old
    // one to be the one playing, so librespot took nothing over when it connected, and the game
    // was silent until the player picked "ReSkate" in Spotify again (seen 2026-12-11). Now the
    // playing is taken back once the account is on the device again (`TakeBack`): Spotify is
    // asked to hand it back, and when no song plays for that, what the game last loaded is loaded
    // again at the song that was playing.
    let mut lost: Option<Lost> = None;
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
                        Some(line) => asked_between(line, &mut lost),
                    },
                }
            },
        };

        if let Ok(mut active) = ACTIVE_DEVICE.lock() {
            *active = None; // (said anew as this session connects)
        }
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
                        lost = None; // (the next account is not the one that was playing)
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
                    line = asked.recv() => match line.as_deref() {
                        Some("quit") | None => return,
                        Some(line) => asked_between(line, &mut lost),
                    },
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
        // Whether a song is playing in this session, what the session before left to take back
        // (`lost`), and the step of that to come, with when. Let go when the game asks anything of
        // the device meanwhile: the player has gone on by themselves. (See `TakeBack` for the rest
        // of what lets it go, which is what the review of 2026-12-12 asked: a step used to be
        // taken whenever no song played at its time, which played again a song the player had
        // paused since it came back, and took back what they had moved to another device.)
        let own = session.device_id().to_string();
        let connected_at = Instant::now();
        let mut reloading = false;
        let mut sounding = Sounding::default();
        let mut to_take_back: Option<Lost> = lost.take().filter(|lost| lost.at.elapsed() < TAKE_BACK_WITHIN);
        let mut take_back: Option<(Instant, TakeBack)> = to_take_back.as_ref().map(|_| (Instant::now() + TAKE_BACK_AFTER, TakeBack::Transfer));
        let mut taking_back = false;
        // (When the playing that is taken back was lost: a pause asked from another device
        // since is of the song that is coming, in this session or one before. `paused_after`.)
        let lost_at: Option<Instant> = to_take_back.as_ref().map(|lost| lost.at);

        loop {
            let retry_wake = retry_at;
            let take_back_wake = take_back.map(|(at, _)| at);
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
                            let pause_asked = pause_asked_at();
                            match left_by(held_elsewhere(active_now().as_deref(), &own), sounding.was_on(Instant::now()), paused_since(pause_asked, sounding.played_at), take_back.is_some(), paused_after(pause_asked, lost_at)) {
                                Left::Elsewhere => log::info!("the connection to Spotify ended under the device while another device was the one playing; nothing is taken back"),
                                Left::Playing => {
                                    log::warn!("the connection to Spotify ended under the device while a song was playing; the playing is taken back once the account is on it again");
                                    lost = Some(Lost { at: Instant::now(), load: last_load.clone(), track: sounding.track.clone(), options: sounding.options.clone() });
                                }
                                Left::PauseAsked => log::warn!("the connection to Spotify ended under the device just after a pause was asked of it from another device: the song is left paused, and nothing is taken back"),
                                // (It ended again before the playing was back: still to be taken back.)
                                Left::Pending => lost = to_take_back.take(),
                                Left::Paused => log::warn!("the connection to Spotify ended under the device again after the song handed back to it was paused from another device: it is left paused, and nothing is taken back"),
                                // (Not a warning: an idle device's connection ends now and then.)
                                Left::Nothing => log::info!("the connection to Spotify ended under the device with no song playing; nothing is taken back"),
                            }
                            credentials = cache.as_ref().and_then(|cache| cache.credentials()).or_else(|| Some(kept.clone()));
                            tokio::select! {
                                _ = tokio::time::sleep(Duration::from_secs(3)) => {}
                                line = asked.recv() => match line.as_deref() {
                                    Some("quit") | None => return,
                                    Some(line) => asked_between(line, &mut lost),
                                },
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
                            if settles(&event, &mut sounding, &own) {
                                take_back = None;
                                to_take_back = None;
                            }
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
                    _ = sleep_until(take_back_wake) => {
                        let Some((_, next)) = take_back.take() else { continue };
                        match step(sounding.on, paused_after(pause_asked_at(), lost_at), active_now().as_deref(), &own, connected_at.elapsed()) {
                            // (librespot takes the playing over by itself when Spotify holds no
                            // device to be the one playing.)
                            Step::Back => {
                                to_take_back = None;
                                continue;
                            }
                            Step::Paused => {
                                log::warn!("the song handed back to the device was paused from another device before it played: it is left paused, and nothing more is taken back");
                                to_take_back = None;
                                continue;
                            }
                            Step::Elsewhere => {
                                log::warn!("Spotify holds another device to be the one playing: the playing is left there, and nothing is taken back");
                                to_take_back = None;
                                continue;
                            }
                            Step::Wait => {
                                take_back = Some((Instant::now() + ACTIVE_LOOKED_FOR_EVERY, next));
                                continue;
                            }
                            Step::Unknown => {
                                log::warn!("Spotify has not said which device is the one playing, so nothing is taken back; to play on the device again, pick \"ReSkate\" in Spotify's device list");
                                to_take_back = None;
                                continue;
                            }
                            Step::Go => {}
                        }
                        match next {
                            TakeBack::Transfer => {
                                log::warn!("the account is on the device again; Spotify is asked to hand the playing back to it");
                                take_back = Some((Instant::now() + PLAY_AFTER_TAKE_BACK, TakeBack::Play));
                                taking_back = true;
                                "transfer".to_string()
                            }
                            // (What was taken back is as it was left with Spotify, which is playing; when
                            // it does not play by itself, it is asked to.)
                            TakeBack::Play => {
                                take_back = Some((Instant::now() + RELOAD_AFTER_PLAY, TakeBack::Reload));
                                taking_back = true;
                                "play".to_string()
                            }
                            // (Spotify did not hand it back, or what came does not play: the game's own
                            // load is given again, which makes the device the one playing by itself.
                            // Shuffle and repeat as they were. Looked at once more before it is given,
                            // after the moment a load waits: `reloading`.)
                            TakeBack::Reload => match to_take_back.take() {
                                Some(Lost { load: Some(load), track, options: were, .. }) => {
                                    if load.starts_with("shuffle") {
                                        log::warn!("the playing did not come back from Spotify; what the game last loaded is loaded again (a shuffled start: shuffled anew, not at the song that was playing)");
                                    } else {
                                        log::warn!("the playing did not come back from Spotify; what the game last loaded is loaded again, at the song that was playing");
                                    }
                                    options = were;
                                    take_back = Some((Instant::now() + SEEN_AFTER_RELOAD, TakeBack::Seen));
                                    taking_back = true;
                                    reloading = true;
                                    load_again(&load, track.as_deref())
                                }
                                _ => {
                                    log::warn!("the playing did not come back to the device, and the game had loaded nothing to load again; to play on it again, pick \"ReSkate\" in Spotify's device list");
                                    continue;
                                }
                            },
                            // (Whether Spotify did as asked is not told to the device: what is known is
                            // that no song plays.)
                            TakeBack::Seen => {
                                log::warn!("the playing did not come back to the device; to play on it again, pick \"ReSkate\" in Spotify's device list");
                                continue;
                            }
                        }
                    }
                    line = asked.recv() => match line {
                        Some(line) => line,
                        None => return,
                    },
                },
            };

            // (Anything the game asks of the device: what was to be taken back is let go. Not for
            // a load given again over a key that did not come, which is this loop's own.)
            if !std::mem::take(&mut taking_back) && !retrying && !line.starts_with("retry") {
                take_back = None;
                to_take_back = None;
            }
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
                            Some(event) => {
                                if settles(&event, &mut sounding, &own) {
                                    take_back = None;
                                    to_take_back = None;
                                }
                                heard(event, &mut options, &mut retry_at, &mut retries);
                            }
                            None => break,
                        },
                    }
                }
                while let Ok(more) = asked.try_recv() {
                    waiting.push_back(more);
                }
                // (The game's load given again to take the playing back, `TakeBack::Reload`: not
                // when a song has played meanwhile, the playing has gone to another device, the
                // player has paused what was coming back, or the game has asked something of the
                // device, in the moment it waited.)
                if std::mem::take(&mut reloading)
                    && (take_back.is_none()
                        || held_elsewhere(active_now().as_deref(), &own)
                        || paused_after(pause_asked_at(), lost_at)
                        || waiting.iter().any(|later| lets_go(later)))
                {
                    log::info!("what the game last loaded is not loaded again after all: the player has gone on since");
                    take_back = None;
                    continue;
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
                // (Paused by the player whatever librespot's player makes of it: one that stopped
                // over songs it could not load says nothing to a pause, and what it was playing
                // would be taken back as lost. The same for the game's word that the player has
                // gone on some other way, which asks nothing of Spotify.)
                Some("pause") => {
                    sounding.pauses();
                    spirc.pause()
                }
                Some("let-go") => {
                    sounding.leaves();
                    Ok(())
                }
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
    // (Debug: `Log` takes of those only what it reads itself.)
    let _ = log::set_logger(&Log).map(|()| log::set_max_level(log::LevelFilter::Debug));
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
    fn whether_a_song_was_playing_when_the_session_ended() {
        let start = Instant::now();
        let after = |seconds| start + Duration::from_secs(seconds);
        let (a, b, c) = (Some("spotify:track:a"), Some("spotify:track:b"), Some("spotify:track:c"));
        let plays = |sounding: &mut Sounding, song: Option<&str>| sounding.plays(song.map(str::to_string), Instant::now());
        let mut sounding = Sounding::default();
        assert!(!sounding.was_on(start), "nothing has played");
        sounding.stops(start);
        assert!(!sounding.was_on(after(1)), "stopped with nothing playing: not one that was");
        plays(&mut sounding, a);
        assert!(sounding.was_on(after(600)), "playing: however long");
        // The session ends, and librespot stops its player a moment before that is seen.
        sounding.stops(after(600));
        assert!(sounding.was_on(after(601)), "stopped a moment before the end: it was playing");
        assert!(!sounding.was_on(after(600) + STOPPED_BY_THE_END), "stopped a while before: the player's doing");
        // Stopped again with nothing playing: the first stop's time stands.
        sounding.stops(after(700));
        assert!(!sounding.was_on(after(701)));
        plays(&mut sounding, a);
        assert!(sounding.was_on(after(703)), "playing again");

        // The connection goes while a song plays (seen 2026-12-12): the songs to come cannot be
        // loaded ahead of time, the song runs out, none after it can be loaded, and librespot
        // stops, half a minute or more before the session ends.
        sounding.fails(b, after(710));
        sounding.fails(c, after(711));
        sounding.runs_out(a);
        sounding.fails(b, after(715));
        sounding.stops(after(718));
        assert!(sounding.was_on(after(750)), "stopped over songs that could not be loaded: it was playing");
        assert!(!sounding.was_on(after(718) + LOST_BY_THE_END), "not for ever");
        // It goes as the song runs out: none was loaded ahead of time before.
        plays(&mut sounding, a);
        sounding.runs_out(a);
        sounding.fails(b, after(800));
        sounding.stops(after(801));
        assert!(sounding.was_on(after(830)));
        // The song that was playing could not be gone on with.
        plays(&mut sounding, a);
        sounding.fails(a, after(900));
        sounding.stops(after(901));
        assert!(sounding.was_on(after(930)));
        // The stop comes before the word that a song could not be loaded...
        plays(&mut sounding, a);
        sounding.stops(after(1000));
        sounding.fails(b, after(1001));
        assert!(sounding.was_on(after(1030)));
        // ... but not long before.
        plays(&mut sounding, a);
        sounding.stops(after(1100));
        sounding.fails(b, after(1100) + STOPPED_BY_THE_END);
        assert!(!sounding.was_on(after(1110)));
        // One song Spotify does not have, loaded ahead of time and gone past: the next one plays,
        // and its stop is as any other.
        plays(&mut sounding, a);
        sounding.fails(b, after(1200));
        sounding.runs_out(a);
        plays(&mut sounding, c);
        sounding.stops(after(1300));
        assert!(sounding.was_on(after(1301)) && !sounding.was_on(after(1300) + STOPPED_BY_THE_END));
    }

    #[test]
    fn a_song_the_player_paused_was_not_playing_when_the_session_ended() {
        let start = Instant::now();
        let after = |seconds| start + Duration::from_secs(seconds);
        let (a, b) = (Some("spotify:track:a"), Some("spotify:track:b"));
        let plays = |sounding: &mut Sounding, song: Option<&str>| sounding.plays(song.map(str::to_string), Instant::now());
        let mut sounding = Sounding::default();
        plays(&mut sounding, a);
        sounding.pauses();
        assert!(!sounding.was_on(after(1)), "paused: not taken back");
        sounding.stops(after(1));
        assert!(!sounding.was_on(after(2)), "and stopped while paused: nor then");
        // A song to come could not be loaded ahead of time while this one played on, and the
        // player paused it: paused, though the session ends within two minutes (the review,
        // 2026-12-12).
        plays(&mut sounding, a);
        sounding.fails(b, after(10));
        sounding.pauses();
        assert!(!sounding.was_on(after(11)) && !sounding.was_on(after(100)));
        sounding.stops(after(12));
        assert!(!sounding.was_on(after(13)));
        // Played again and paused, with that song still not to be loaded.
        plays(&mut sounding, a);
        sounding.pauses();
        assert!(!sounding.was_on(after(21)));
        // Paused in the game while the connection was gone, before librespot stopped over the
        // songs it could not load, and after (`run` takes the game's "pause" for a pause whatever
        // the player says of it).
        plays(&mut sounding, a);
        sounding.fails(a, after(30));
        sounding.pauses();
        sounding.stops(after(31));
        assert!(!sounding.was_on(after(32)));
        plays(&mut sounding, a);
        sounding.runs_out(a);
        sounding.fails(b, after(40));
        sounding.stops(after(41));
        assert!(sounding.was_on(after(42)));
        sounding.pauses();
        assert!(!sounding.was_on(after(43)));
        // The playing went to another device, which stops this one's player.
        plays(&mut sounding, a);
        sounding.fails(b, after(50));
        sounding.leaves();
        sounding.stops(after(51));
        assert!(!sounding.was_on(after(52)));
    }

    #[test]
    fn the_device_spotify_holds_to_be_the_one_playing() {
        // (librespot-connect 0.8.0's lines, as spirc.rs writes them.)
        assert_eq!(active_device("active device is <abc123> with session <s1>"), Some("abc123"));
        assert_eq!(active_device("active device is <> with session <s1>"), Some(""));
        assert_eq!(active_device("cluster update: Ok(DEVICE_STATE_CHANGED) from abc123, def456, active device: def456"), Some("def456"));
        assert_eq!(active_device("cluster update: Ok(DEVICES_DISAPPEARED) from abc123, active device: "), Some(""));
        assert_eq!(active_device("got empty transfer state, do nothing"), Some(""));
        assert_eq!(active_device("trying to take over control automatically, session_id: s1"), Some(""));
        for other in ["device became inactive", "active device is", "cluster update: ", "successfully put connect state for abc123 with connection-id x", ""] {
            assert_eq!(active_device(other), None, "{other}");
        }
        assert!(held_elsewhere(Some("phone"), "own"));
        assert!(!held_elsewhere(Some("own"), "own"), "this one, as the session before left it");
        assert!(!held_elsewhere(Some(""), "own"), "none");
        assert!(!held_elsewhere(None, "own"), "not said");
    }

    #[test]
    fn what_a_step_of_taking_the_playing_back_comes_to() {
        let soon = Duration::from_secs(1);
        assert_eq!(step(false, false, Some("own"), "own", soon), Step::Go, "Spotify holds the session that ended to be the one playing");
        assert_eq!(step(false, false, Some(""), "own", soon), Step::Go, "or none");
        assert_eq!(step(true, false, Some("own"), "own", soon), Step::Back, "a song plays: nothing more is asked");
        assert_eq!(step(false, false, Some("phone"), "own", soon), Step::Elsewhere, "the player took it to another device");
        assert_eq!(step(false, false, None, "own", soon), Step::Wait, "not said yet");
        assert_eq!(step(false, false, None, "own", ACTIVE_KNOWN_WITHIN), Step::Unknown, "nor will it be");
        assert_eq!(step(false, false, Some("phone"), "own", ACTIVE_KNOWN_WITHIN), Step::Elsewhere);
    }

    /// The second review of 2026-12-12: the player's events as the playing is taken back, in
    /// both orders, and what the steps after them come to.
    #[test]
    fn a_pause_asked_while_the_song_taken_back_loads_ends_the_taking_back() {
        assert!(pause_asked("handling: 'endpoint: pause' from 5f2b0c8e9d1a4b7c"), "librespot's line for a pause Spotify passed on");
        assert!(!pause_asked("handling: 'endpoint: resume' from 5f2b0c8e9d1a4b7c") && !pause_asked("handling: 'endpoint: transfer' from 5f2b0c8e9d1a4b7c"));
        assert!(!pause_asked("handling: 'endpoint: unknown pause' from 5f2b0c8e9d1a4b7c") && !pause_asked("cluster update: DEVICE_STATE_CHANGED from x, active device: y"));

        let start = Instant::now();
        let lost = start + Duration::from_secs(10);
        assert!(paused_after(Some(lost + Duration::from_secs(2)), Some(lost)), "a pause asked after the playing was lost: of the song that is coming");
        assert!(!paused_after(Some(start), Some(lost)), "one from before: of what played then");
        assert!(!paused_after(None, Some(lost)), "none asked");
        assert!(!paused_after(Some(start), None), "nothing being taken back");

        let song = || librespot_core::SpotifyUri::from_uri("spotify:track:4uLU6hMCjMI75M1A2tKUQC").unwrap();
        let (soon, own) = (Duration::from_secs(6), "own");
        // It plays, and the player pauses it then: let go at the first, whatever follows.
        let mut sounding = Sounding::default();
        assert!(settles(&PlayerEvent::Playing { play_request_id: 1, track_id: song(), position_ms: 0 }, &mut sounding, own), "a song plays: it is back, and the rest is let go");
        assert!(!settles(&PlayerEvent::Paused { play_request_id: 1, track_id: song(), position_ms: 900 }, &mut sounding, own));
        // It is paused while it loads, and has never played: the events alone let go of nothing.
        let mut sounding = Sounding::default();
        assert!(!settles(&PlayerEvent::Loading { play_request_id: 1, track_id: song(), position_ms: 0 }, &mut sounding, own));
        assert!(!settles(&PlayerEvent::Paused { play_request_id: 1, track_id: song(), position_ms: 0 }, &mut sounding, own));
        assert!(!sounding.on);
        // Asked by the player from Spotify: no play follows, nor a load given again.
        assert_eq!(step(sounding.on, true, Some(own), own, soon), Step::Paused, "paused by the player while it loaded: left paused");
        assert_eq!(step(sounding.on, true, Some(""), own, soon), Step::Paused);
        // Not asked by anyone (it came back paused, as Spotify had it), or nothing came at all:
        // the device is still asked to play, and then given its load again.
        assert_eq!(step(sounding.on, false, Some(own), own, soon), Step::Go, "came back paused with no pause asked: still asked to play");
        assert_eq!(step(false, false, Some(own), own, soon), Step::Go, "nothing came back: the next step is still taken");
        assert_eq!(step(true, true, Some(own), own, soon), Step::Back, "a song that plays is back, whatever was asked before it did");
    }

    /// The third review of 2026-12-12: the connection ends a second time while the song handed
    /// back is still being taken back, on either side of the time to ask the device to play.
    #[test]
    fn a_pause_asked_of_the_song_taken_back_is_kept_when_the_connection_ends_again() {
        // The song handed back loads, is paused from another device, and has never played
        // (the events of the test above): the session's own state at its end.
        let song = || librespot_core::SpotifyUri::from_uri("spotify:track:4uLU6hMCjMI75M1A2tKUQC").unwrap();
        let own = "own";
        let mut sounding = Sounding::default();
        settles(&PlayerEvent::Loading { play_request_id: 1, track_id: song(), position_ms: 0 }, &mut sounding, own);
        settles(&PlayerEvent::Paused { play_request_id: 1, track_id: song(), position_ms: 0 }, &mut sounding, own);
        // The playing was lost, the account was on again three seconds later, the playing was
        // asked back a second after that, and the pause was asked while the song loaded.
        let lost_at = Instant::now();
        let connected = lost_at + Duration::from_secs(3);
        let asked_back = connected + TAKE_BACK_AFTER;
        let pause = Some(asked_back + Duration::from_millis(400));
        let paused = paused_after(pause, Some(lost_at));
        assert!(paused);

        // The connection ends again before the time to ask the device to play (1.8 s after the
        // account was on): that step is still to come, and with the pause asked nothing is
        // left for the next session.
        let early = connected + Duration::from_millis(1800);
        assert!(early < asked_back + PLAY_AFTER_TAKE_BACK);
        assert_eq!(left_by(false, sounding.was_on(early), false, true, paused), Left::Paused, "paused, then the connection ended again before the play: nothing to take back");
        // And after it (5.8 s): that step saw the pause and let go of the rest, so that
        // nothing was still to come.
        let late = connected + Duration::from_millis(5800);
        assert!(late > asked_back + PLAY_AFTER_TAKE_BACK);
        assert_eq!(step(sounding.on, paused, Some(own), own, Duration::from_secs(5)), Step::Paused);
        assert_eq!(left_by(false, sounding.was_on(late), false, false, paused), Left::Nothing, "and after it: nothing either");
        // Were it carried all the same, the next session counts the pause from when the
        // playing was lost, not from its own asking back: its first step lets go as well.
        let next_connected = early + Duration::from_secs(3);
        assert!(pause.unwrap() < next_connected && paused_after(pause, Some(lost_at)));
        assert_eq!(step(false, paused_after(pause, Some(lost_at)), Some(own), own, TAKE_BACK_AFTER), Step::Paused, "a pause from the session before is known of in the next");
        // And one asked in a session before its own asking back (the device was still the one
        // playing, from the session before it).
        let before_asking = Some(connected + Duration::from_millis(300));
        assert_eq!(step(false, paused_after(before_asking, Some(lost_at)), Some(own), own, TAKE_BACK_AFTER), Step::Paused, "paused before the playing was asked back in this session: not asked back");

        // The same events with no pause asked (the song came back paused, as Spotify had it):
        // still to be taken back in the next session, and its steps are taken.
        assert_eq!(left_by(false, sounding.was_on(early), false, true, paused_after(None, Some(lost_at))), Left::Pending, "came back paused with no pause asked: carried to the next session");
        assert_eq!(step(sounding.on, paused_after(None, Some(lost_at)), Some(own), own, TAKE_BACK_AFTER), Step::Go);
        // A pause from before the playing was lost is of what played then.
        let earlier = lost_at.checked_sub(Duration::from_secs(30)).unwrap_or(lost_at);
        assert_eq!(left_by(false, sounding.was_on(early), false, true, earlier < lost_at && paused_after(Some(earlier), Some(lost_at))), Left::Pending);

        // What came back played after the pause (the player played it again): a song that is
        // playing when the connection ends is taken back, as any.
        sounding.plays(song().to_uri().ok(), pause.unwrap() + Duration::from_secs(1));
        assert_eq!(left_by(false, sounding.was_on(late), paused_since(pause, sounding.played_at), false, paused), Left::Playing, "played again since: taken back as any song that was playing");
        // And the playing gone to another device comes before all of it.
        assert_eq!(left_by(true, true, true, true, false), Left::Elsewhere);
        assert_eq!(left_by(false, false, false, false, false), Left::Nothing, "an idle device: nothing");
    }

    /// The fourth review of 2026-12-12: the song handed back plays, a pause is asked of it
    /// from another device, and the connection ends before the device has said that it
    /// paused. The order of the song beginning to play and of the pause being asked decides.
    #[test]
    fn a_pause_asked_after_the_song_began_to_play_is_kept_when_the_connection_ends_before_it_is_said() {
        let song = || librespot_core::SpotifyUri::from_uri("spotify:track:4uLU6hMCjMI75M1A2tKUQC").unwrap();
        let own = "own";
        let start = Instant::now();
        let at = |milliseconds: u64| start + Duration::from_millis(milliseconds);
        let left = |sounding: &Sounding, pause: Option<Instant>, now: Instant| left_by(false, sounding.was_on(now), paused_since(pause, sounding.played_at), false, false);

        // Playing, the pause asked, and the end.
        let mut sounding = Sounding::default();
        sounding.plays(song().to_uri().ok(), at(1000));
        let pause = Some(at(2000));
        assert!(sounding.was_on(at(2100)), "the device has not said that it paused: the song still counts as playing");
        assert_eq!(left(&sounding, pause, at(2100)), Left::PauseAsked, "playing, a pause asked, the end: nothing to take back");
        // The same, and what was playing is stopped by the session's end before it paused.
        sounding.stops(at(2050));
        assert!(sounding.was_on(at(2100)));
        assert_eq!(left(&sounding, pause, at(2100)), Left::PauseAsked, "stopped by the end with the pause asked: nothing either");
        // Playing, the pause asked, the device says paused, and the end: no song was playing.
        let mut sounding = Sounding::default();
        sounding.plays(song().to_uri().ok(), at(1000));
        sounding.pauses();
        assert_eq!(left(&sounding, pause, at(2100)), Left::Nothing, "paused before the end: nothing, as before");
        // The pause asked, then playing (the player played it again), and the end.
        let mut sounding = Sounding::default();
        sounding.plays(song().to_uri().ok(), at(3000));
        assert_eq!(left(&sounding, pause, at(3100)), Left::Playing, "a pause asked, playing after it, the end: taken back");
        // Paused and played again in turn: the last of the two decides.
        sounding.pauses();
        sounding.plays(song().to_uri().ok(), at(5000));
        assert_eq!(left(&sounding, Some(at(4000)), at(5100)), Left::Playing);
        assert_eq!(left(&sounding, Some(at(6000)), at(6100)), Left::PauseAsked);
        // A pause asked and then a resume, with neither said by the device yet: the pause no
        // longer stands, and the song that still counts as playing is taken back.
        let resume = "handling: 'endpoint: resume' from 5f2b0c8e9d1a4b7c";
        assert!(music_asked(resume) && music_asked("handling: 'endpoint: play' from x"));
        assert!(!music_asked("handling: 'endpoint: pause' from x") && !music_asked("handling: 'endpoint: transfer' from x") && !music_asked("handling: 'endpoint: unknown play' from x") && !music_asked("handling: 'endpoint: played' from x"));
        assert!(!music_asked("handling: 'endpoint: skip_next' from x") && !music_asked("handling: 'endpoint: skip_prev' from x"), "a skip leaves a paused song's next one paused");
        let asked = pause_standing(None, "handling: 'endpoint: pause' from 5f2b0c8e9d1a4b7c", at(6000));
        assert_eq!(asked, Some(at(6000)));
        assert_eq!(pause_standing(asked, "handling: 'endpoint: seek_to' from x", at(6050)), asked, "any other line leaves it as it was");
        assert_eq!(left(&sounding, pause_standing(asked, "handling: 'endpoint: skip_next' from x", at(6050)), at(6100)), Left::PauseAsked, "paused and then skipped: still paused");
        assert_eq!(left(&sounding, pause_standing(asked, resume, at(6050)), at(6100)), Left::Playing, "paused and resumed again from the other device: taken back");
        // No pause asked, and none with no song having played: as before.
        assert_eq!(left(&sounding, None, at(5100)), Left::Playing, "no pause asked: taken back as any song that was playing");
        assert!(!paused_since(pause, None) && !paused_since(None, None));
        // The playing gone to another device comes before it.
        assert_eq!(left_by(true, true, true, false, false), Left::Elsewhere);
        // And the device's own word for a song that plays is what sets the time.
        let mut sounding = Sounding::default();
        let before = Instant::now();
        settles(&PlayerEvent::Playing { play_request_id: 1, track_id: song(), position_ms: 0 }, &mut sounding, own);
        assert!(sounding.played_at.is_some_and(|played| played >= before));
        assert!(!paused_since(before.checked_sub(Duration::from_secs(1)), sounding.played_at), "a pause from before it played does not hold it back");
    }

    #[test]
    fn what_the_game_asks_between_sessions_lets_go_of_what_was_to_be_taken_back() {
        let lost = || Some(Lost { at: Instant::now(), load: Some("load spotify:playlist:p".to_string()), track: None, options: Options::default() });
        for line in ["pause", "let-go", "load spotify:playlist:q", "tracks 0 spotify:track:a", "play"] {
            let mut kept = lost();
            asked_between(line, &mut kept);
            assert!(kept.is_none(), "{line}");
        }
        // (This library's own, over a key that did not come: not the player's doing.)
        let mut kept = lost();
        asked_between("retry spotify:track:a", &mut kept);
        assert!(kept.is_some());
    }

    #[test]
    fn the_load_given_again_at_the_song_that_was_playing() {
        let song = Some("spotify:track:b");
        assert_eq!(load_again("load spotify:playlist:p spotify:track:a", song), "load spotify:playlist:p spotify:track:b");
        assert_eq!(load_again("load spotify:playlist:p", song), "load spotify:playlist:p spotify:track:b");
        assert_eq!(load_again("load spotify:playlist:p spotify:track:a", None), "load spotify:playlist:p spotify:track:a", "no song known: as it was");
        assert_eq!(load_again("tracks 0 spotify:track:a spotify:track:b spotify:track:c", song), "tracks 1 spotify:track:a spotify:track:b spotify:track:c");
        assert_eq!(load_again("tracks 2 spotify:track:a spotify:track:x spotify:track:c", song), "tracks 2 spotify:track:a spotify:track:x spotify:track:c", "a song not among them: as it was");
        assert_eq!(load_again("shuffle spotify:user:u:collection", song), "shuffle spotify:user:u:collection", "a shuffled start: as it was");
        assert!(loads(&load_again("load spotify:playlist:p", song)) && loads(&load_again("tracks 0 spotify:track:b", song)));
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
