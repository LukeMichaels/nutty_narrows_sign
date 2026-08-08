#include <FastLED.h>
#include <math.h>
#include "esp_random.h"

#define DATA_PIN 16 // QuinLED Dig-Quad (ESP32) LED output 1 = GPIO16

// ---- Physical layout ---------------------------------------------------
// The sign is a matrix of WS2812 strips (60 LEDs/m, evenly spaced).
//   WIDTH  = LEDs per row (per strip)
//   HEIGHT = number of rows (strips)
#define WIDTH 31
#define HEIGHT 11
#define NUM_LEDS (WIDTH * HEIGHT) // 341

#define BRIGHTNESS 180

// How long each pattern plays before the sign advances to the next one.
#define SECONDS_PER_PATTERN 60

CRGB leds[NUM_LEDS];

// ---- Coordinate system -------------------------------------------------
// x: column, 0 = LEFT  .. WIDTH-1  = RIGHT
// y: row,    0 = BOTTOM .. HEIGHT-1 = TOP
//
// The data line is wired as a serpentine (snake) that STARTS at the
// lower-right corner and zig-zags UP to the upper-left corner:
//
//   Row 0 (bottom): index 0..30   runs RIGHT -> LEFT   (starts lower-right)
//   Row 1:          index 31..61  runs LEFT  -> RIGHT
//   Row 2:          index 62..92  runs RIGHT -> LEFT
//   ...alternating...
//   Row 10 (top):                 runs RIGHT -> LEFT, ends upper-left
//
// Even rows travel right->left, odd rows travel left->right.
uint16_t XY(uint8_t x, uint8_t y)
{
    uint16_t base = (uint16_t)y * WIDTH;
    if (y & 0x01)
    {
        // Odd row: left -> right
        return base + x;
    }
    else
    {
        // Even row: right -> left
        return base + (WIDTH - 1 - x);
    }
}

// =======================================================================
//  PATTERNS
//  Each function draws ONE frame into leds[]. It is called repeatedly by
//  loop(). Any state that must survive between frames is declared `static`
//  inside the function. All of them overwrite every pixel every frame, so
//  no clearing is needed when the scheduler switches between them.
// =======================================================================

// ---- 1. Rainbow Wave ---------------------------------------------------
// Linear rainbow of vertical bands sweeping left->right. Hue depends only
// on the column, so every LED in a column shares a color and the wave
// stays consistent as it crosses all the letters.
void patternRainbowWave()
{
    static uint8_t hueOffset = 0;
    const uint8_t hueStepPerColumn = 255 / WIDTH; // ~8 => one full rainbow across the sign

    for (uint8_t x = 0; x < WIDTH; x++)
    {
        uint8_t hue = (uint8_t)(x * hueStepPerColumn) - hueOffset; // subtract => travels RIGHT
        CRGB color = CHSV(hue, 255, 255);
        for (uint8_t y = 0; y < HEIGHT; y++)
        {
            leds[XY(x, y)] = color;
        }
    }
    hueOffset++;
}

// ---- 2. Plasma (noise field) ------------------------------------------
// Organic "waves of color" that generate and drift around the surface
// unpredictably. Instead of fixed sine waves, this samples a Perlin-noise
// field: smooth blobs of color that continuously evolve. The sample window
// wanders via two out-of-sync oscillators (x/y) while the field itself
// slowly morphs (z), so the motion never settles into a repeating path.
void patternPlasma()
{
    static uint16_t t = 0;

    const uint16_t SCALE = 30; // spatial zoom: smaller = bigger, softer blobs

    // Where we sample the noise field this frame. beatsin16 makes the window
    // slide back and forth at two different rates so color waves wander
    // rather than march in a straight line; t evolves the field over time.
    uint16_t xOffset = beatsin16(1, 0, 4000);
    uint16_t yOffset = beatsin16(2, 0, 4000);
    uint16_t zOffset = t;

    for (uint8_t x = 0; x < WIDTH; x++)
    {
        for (uint8_t y = 0; y < HEIGHT; y++)
        {
            uint8_t raw = inoise8(x * SCALE + xOffset, y * SCALE + yOffset, zOffset);

            // inoise8 clusters around the middle of its range; stretch it so
            // the palette gets used from end to end (richer color spread).
            int stretched = ((int)raw - 128) * 3 / 2 + 128;
            uint8_t index = constrain(stretched, 0, 255);

            // PartyColors_p contains some intentionally dark entries, which
            // made the field look dim. maximizeBrightness() scales each pixel
            // up so its brightest channel is full, keeping the hue but losing
            // the dimness.
            CRGB c = ColorFromPalette(PartyColors_p, index, 255);
            c.maximizeBrightness();
            leds[XY(x, y)] = c;
        }
    }
    t += 2; // evolution speed of the color waves (lower = slower, more ambient)
}

// ---- 3. Fire -----------------------------------------------------------
// Each column has a vertical "heat" profile that cools, drifts upward,
// and randomly sparks at the bottom (row 0).
// Heat is mapped through FastLED's built-in fire palette.
void patternFire()
{
    static byte heat[WIDTH * HEIGHT]; // persists between frames

    const uint8_t COOLING = 55;  // higher = shorter flames
    const uint8_t SPARKING = 80; // higher = more roaring base (lowered = calmer)

    // Advance the fire SIMULATION on a slow tick rather than every frame.
    // This is the key to calming it down: the flames still render at full
    // framerate, but the flicker itself only updates ~13x/sec instead of 60,
    // so the motion reads as a slow, ambient burn. Raise the ms for calmer.
    EVERY_N_MILLISECONDS(75)
    {
        for (uint8_t x = 0; x < WIDTH; x++)
        {
            // 1) Cool every cell in this column a little.
            for (uint8_t y = 0; y < HEIGHT; y++)
            {
                uint8_t i = y * WIDTH + x;
                heat[i] = qsub8(heat[i], random8(0, ((COOLING * 10) / HEIGHT) + 2));
            }
            // 2) Heat drifts up and blurs (row 0 = bottom).
            for (uint8_t y = HEIGHT - 1; y >= 2; y--)
            {
                heat[y * WIDTH + x] = (heat[(y - 1) * WIDTH + x] + heat[(y - 2) * WIDTH + x] + heat[(y - 2) * WIDTH + x]) / 3;
            }
            // 3) Randomly ignite new sparks near the bottom.
            if (random8() < SPARKING)
            {
                uint8_t y = random8(2);
                heat[y * WIDTH + x] = qadd8(heat[y * WIDTH + x], random8(160, 255));
            }
        }
    }

    // Render the current heat every frame (independent of the sim tick).
    for (uint8_t x = 0; x < WIDTH; x++)
    {
        for (uint8_t y = 0; y < HEIGHT; y++)
        {
            leds[XY(x, y)] = HeatColor(heat[y * WIDTH + x]);
        }
    }
}

// ---- 4. Tunnel ---------------------------------------------------------
// Concentric rings of hue radiating from the center, with a brightness
// ripple that makes them read as a tunnel travelling inward.
void patternTunnel()
{
    static uint8_t t = 0;
    const float cx = (WIDTH - 1) / 2.0f;
    const float cy = (HEIGHT - 1) / 2.0f;

    for (uint8_t x = 0; x < WIDTH; x++)
    {
        for (uint8_t y = 0; y < HEIGHT; y++)
        {
            float dx = x - cx;
            float dy = y - cy;
            uint8_t d = (uint8_t)(sqrtf(dx * dx + dy * dy) * 16.0f);
            uint8_t hue = d - t;               // color rings move inward
            uint8_t bri = sin8(d * 2 - t * 2); // brightness ripple adds depth
            leds[XY(x, y)] = CHSV(hue, 255, bri);
        }
    }
    t += 3;
}

// ---- 5. Twinkle --------------------------------------------------------
// Soft colored sparkles that fade out.
// Each frame the whole sign dims a little, then a few random pixels light
// up at random hues and brightnesses. Because it fades (rather than
// overwriting) it also makes a nice dissolve when arriving from another
// pattern.
void patternTwinkle()
{
    const uint8_t FADE = 8;             // how fast existing sparkles dim (lower = linger longer, gentler)
    const uint8_t SPAWNS_PER_FRAME = 4; // how many new sparkles to attempt
    const uint8_t SPAWN_CHANCE = 90;    // 0-255: higher = denser sparkle field

    fadeToBlackBy(leds, NUM_LEDS, FADE);

    for (uint8_t i = 0; i < SPAWNS_PER_FRAME; i++)
    {
        if (random8() < SPAWN_CHANCE)
        {
            uint16_t pos = random16(NUM_LEDS);
            leds[pos] = CHSV(random8(), 200, 255);    // random color
            leds[pos].fadeToBlackBy(random8(0, 120)); // vary starting brightness
        }
    }
}

// =======================================================================
//  SCHEDULER
//  Add, remove, or reorder patterns here. patternNames[] is only used for the serial log.
// =======================================================================
typedef void (*PatternFn)();

PatternFn patterns[] = {
    patternRainbowWave,
    patternPlasma,
    patternFire,
    patternTwinkle,
    patternTunnel,
};
const char *patternNames[] = {
    "Rainbow Wave",
    "Plasma",
    "Fire",
    "Twinkle",
    "Tunnel",
};
const uint8_t patternCount = sizeof(patterns) / sizeof(patterns[0]);
uint8_t currentPattern = 0;

void setup()
{
    delay(1000); // Wait 1 second after power-on so the power supply can stabilize.

    Serial.begin(115200);

    FastLED.setMaxPowerInVoltsAndMilliamps(5, 30000);
    FastLED.addLeds<WS2812B, DATA_PIN, GRB>(leds, NUM_LEDS);

    FastLED.clear();
    FastLED.show();

    Serial.print("Pattern: ");
    Serial.println(patternNames[currentPattern]);
}

void loop()
{
    // Ramp brightness up from 0 on first power-on instead of snapping to full.
    static uint8_t startupBrightness = 0;
    if (startupBrightness < BRIGHTNESS)
    {
        startupBrightness++;
        FastLED.setBrightness(startupBrightness);
    }

    // Draw the current pattern's frame.
    patterns[currentPattern]();

    // Advance to the next pattern every SECONDS_PER_PATTERN seconds.
    EVERY_N_SECONDS(SECONDS_PER_PATTERN)
    {
        currentPattern = (currentPattern + 1) % patternCount;
        Serial.print("Pattern: ");
        Serial.println(patternNames[currentPattern]);
    }

    FastLED.show();
    FastLED.delay(16); // ~60 fps
}
