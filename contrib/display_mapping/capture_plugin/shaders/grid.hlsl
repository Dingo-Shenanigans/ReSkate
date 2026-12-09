// Draws one set of the display mapping's grid into the world's picture (linear values, before the game's
// post-processing, display mapping and UI), so the screen shows each value as the game's display mapping shows it.
// reskate_values[0].x: the set. 1 to 61: the 27^3 grid, 324 values a set; 900 and up: one grey for the whole set,
// 2^((set - 950) / 4) in every block; 0: nothing drawn (the picture as it was).
//
// The layout, which capture.py reads back by the same rule: a margin of 1/20 of the picture's width each side, between
// them 108 blocks across (16 pixels each at 1920 wide), in three bands: band 0 above 39.5% of the height, band 1 from
// there to 54.5%, band 2 below. The block in band b, bx across, holds grid value g = (set - 1) * 324 + b * 108 + bx,
// k_r = g mod 27, k_g = (g / 27) mod 27, k_b = g / 729, and each channel's picture value is 2^((k - 12) / 2): 1/64 to
// 128 in half stops. Set 61 ends at g = 19682; its blocks past that hold the grey 0.179688, which the fit leaves out.

static const uint blocks_across = 108;
static const uint blocks_per_set = 3 * blocks_across;

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    const float4 picture = reskate_picture.Load(int3(position.xy, 0));
    const float set = reskate_values[0].x;
    if (set < 0.5) return picture;
    const float width = reskate_up_width.w, height = reskate_back_height.w;
    const float margin = width / 20.0;
    const float block = (width - 2.0 * margin) / blocks_across;
    if (position.x < margin || position.x >= width - margin) return picture;
    const uint bx = min((uint)((position.x - margin) / block), blocks_across - 1);
    const uint band = position.y < 0.395 * height ? 0 : position.y < 0.545 * height ? 1 : 2;
    if (set >= 899.5) return float4(exp2((round(set) - 950.0) / 4.0).xxx, 1.0);
    const uint g = ((uint)round(set) - 1) * blocks_per_set + band * blocks_across + bx;
    if (g >= 27 * 27 * 27) return float4(0.179688, 0.179688, 0.179688, 1.0);
    const float3 k = float3(g % 27, (g / 27) % 27, g / 729);
    return float4(exp2((k - 12.0) / 2.0), 1.0);
}
