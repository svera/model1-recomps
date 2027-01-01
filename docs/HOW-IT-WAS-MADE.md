# How Virtua Fighter Recomp was made

This is a write-up of how the port was built and checked, for anyone who wants to know what "recomp" means here, how
much of it comes from MAME, and how AI coding tools were used. The commit history has the detail; this is the overview.

## Pull request checks

The **Tests** GitHub Actions workflow runs eleven ROM-free test targets on Ubuntu 24.04 (x86-64) when a pull
request is opened, updated with new commits, or reopened. It builds SDL3 from the same version and
SHA-256-verified source as release packages. It can also be run manually from the Actions tab.
New updates cancel an older run for the same pull request. ROM-backed checks remain local: CI does
not download game ROMs or require secrets.

## Android releases

When a GitHub release is published, the release workflow builds signed ARM64 APKs for Virtua Racing,
Star Wars Arcade and Wing War alongside the desktop packages. The APKs contain no game ROMs.
The Android job needs these repository Actions secrets:

- `ANDROID_KEYSTORE_BASE64`: the base64-encoded keystore file.
- `ANDROID_KEYSTORE_PASSWORD`: its password.
- `ANDROID_KEY_ALIAS`: the signing key alias.
- `ANDROID_KEY_PASSWORD`: the key password.

For a new signing key, `keytool -genkeypair -keystore model1-release.p12 -storetype PKCS12
-alias model1 -keyalg RSA -keysize 3072 -validity 10000` prompts for the credentials. Encode
the file with `base64 < model1-release.p12 | tr -d '\n'` for the first secret; treat the output
as sensitive and do not commit the keystore or print its contents in CI. PKCS12 uses the same
password for the keystore and key.

Keep the keystore and its credentials backed up securely and use the same signing key for every
release: Android only accepts an update signed by the same key. The locally signed debug and
diagnostics builds normally have a different key; replacing them with a release may require
uninstalling first, which removes their imported ROMs and saves.

The release tag becomes Android's version name and the version in the game log; it must contain
only letters, digits, dot, underscore, plus and hyphen. The release workflow run number is the
version code, so later workflow runs have higher codes; rerunning the same run keeps its code. Do not
recreate the workflow or distribute builds with larger version codes without coordinating the
sequence. The job checks APK signatures and 16 KB native-library alignment before uploading them.
To build the same packages locally, set the four signing variables above plus
`ANDROID_VERSION_NAME` and a positive `ANDROID_VERSION_CODE`, then run `sh tools/android/package.sh`.
The three release variants were also built locally and their signatures and
16 KB alignment checked using the local release key; this does not verify the
values of the GitHub secrets or a published-release workflow run.

## Virtua Racing ray-traced shadows

The opt-in ray-traced shadows experiment retains the Model 1 rasterizer for primary
visibility and adds a hard-shadow ray for each covered 3D pixel. The earlier
prototype tested a few points per face and darkened the whole face, so it could not
draw a car-shaped shadow on a large road polygon.

While walking each viewport's display list, the renderer saves object triangles in
camera space before back-face rejection and frustum clipping. A median-split BVH is
built from those triangles for the viewport batch. Direct screen-space polygons,
foreground/HUD objects, and moiré faces are excluded. As each opaque object face is
rasterized, its screen-space barycentric coordinates and vertex depths recover the
perspective-correct camera-space point. A ray from that point toward the light tests
the BVH; a small normal offset and the original face's ID avoid hitting the receiver
itself. The game's light vector points down in the racing scene, so the visibility
ray uses its opposite, rotated into the same camera space as the triangles. An
occluded pixel is darkened while the existing polygon order remains in place.

The car's original stippled shadows are separate models at polygon addresses `12a822`
(racing) and `12a927` (pit start). Their moiré faces are omitted in the ray-traced
world pass, avoiding a second shadow under each car; other moiré faces remain.
`build/bin/model1_video_test --raytrace-pit-shadow-rom build/vr` checks the pit-start
model submitted by the game. White road paint is part of the track mesh,
not a separate object: the three courses use palette entries `243`, `2b0` and `344`,
with Beginner also using white-line variants `24e` and `24f`, and `23d` on its bridges.
Beginner's yellow hatched road areas use `23e`.
Yellow transverse checkpoint strips use `25d` on Beginner, `35b` on Medium,
and `2ad` on Expert; Expert's orange checkpoint strips use `2ae`.
All follow the same road-paint policy.
Their skid marks are also track-mesh faces, using entries `28c`–`28f`, `2b2`–`2b3`
and `361`–`362`. For static world faces using these entries and a predominantly
upward-facing normal, the renderer keeps the normal rasterized colour and excludes
the face from shadow casting. With reflections enabled, markings enter the BVH as
reflection decals: their traced geometry is lifted by `0.002` model units toward the
camera-facing normal so coplanar asphalt cannot hide their colour. Raster geometry
and ordinary sort-depth bias are unchanged. CPU and GPU shadow rays ignore these
decals. White lines and yellow/orange checkpoint strips receive shadows from cars
and scenery, without casting shadows themselves. They remain in the BVH as
non-casting decals even with reflections disabled so both CPU and GPU rendering
can identify them as shadow receivers. Skid marks remain excluded from shadow
receiving.
The low-poly paint and road meshes are not exactly coplanar: Expert's white lines
can intersect their supporting asphalt by almost `0.2` model units. A numerical
normal offset alone cannot prevent that asphalt from falsely shadowing the paint.
Upward-facing static track faces are tagged as shadow supports; paint receivers
ignore support intersections within a `0.25` model-unit normal-distance tolerance,
scaled by the object transform. This does not move the ray origin past nearby
tyres or other casters: only supporting track faces get the tolerance, and elevated
supports beyond it still cast shadows. CPU, Metal and SDL_GPU tracing apply the
same rule, including local-light visibility; reflections and raster geometry are
unchanged. `build/bin/model1_video_test --road-shadow-rom build/vr` checks real
Expert paint/asphalt intersections without comparing rendered pixels.
The ownership and normal checks avoid
treating car parts or vertical scenery as road markings.
Independently of ray tracing, these markings receive a `0.05` model-unit sort-depth
bias, scaled by the object transform. The pit-exit skids sit slightly above the road;
without the bias, camera pitch can put their maximum depth just behind the asphalt,
which then paints over them. Only the emitted face's sort key changes: geometry and
the inherited flat-depth register remain untouched. The nonvisual regression is
`build/bin/model1_video_test --road-marking-depth`.

Beginner's grandstand seating also contains pre-darkened blue (`21b`) and yellow
(`21e`) panels beneath its roofs. With ray-traced shadows active, the four stand-bearing
course meshes (`8168`, `101c0`, `16210`, `1c2f6`) use the existing exposed blue (`21d`)
and yellow (`21c`) materials for those seating surfaces instead. The roofs then cast
the actual shadows, without double-darkening the panels. The green seats, navy walls,
roofs and geometry remain unchanged; reflections alone preserve the arcade materials.
The remapping also applies to off-screen BVH face colours. Its nonvisual regression is
`build/bin/model1_video_test --raytrace-stands`.

The lettering on the animated start and checkpoint banners is likewise rasterized normally
but excluded from ray tracing; the banner fabric and supports remain in the BVH.
The podium scene mesh (`0x120004`) uses separate, slightly raised faces for its painted
numbers (faces 0–48) and VIRTUA RACING billboard lettering (faces 1244–1417).
These faces also remain normally rasterized but are excluded from the BVH for shadows
and reflections, avoiding raised-letter shadows on their backing surfaces. The podium,
billboard panel and supports, and surrounding scenery remain in the BVH.
Its nonvisual geometry regression is `build/bin/model1_video_test --raytrace-podium-rom build/vr`.
The start-line traffic lights (polygon `0x106ec4`) are likewise drawn normally but kept out of
the BVH, so they cast no shadow.
The screen-space GAME OVER model (`0x100ede`) and the flying GOAL lettering (`0x101777`)
are also excluded from the BVH, for both shadows and reflections. GOAL remains normally
rasterized throughout its handoff from the player's car record to the still world,
but cannot cast a shadow onto the track or car. These object exclusions are selected
by VR's gameplay object callback through
the generic `object_effects::raytrace` flag, which defaults to enabled; the shared renderer
does not identify these VR models. GAME OVER's foreground classification also keeps it out
of the BVH independently of the callback. Traffic lights remain in reflections-only scenes, preserving
the existing behavior. Their nonvisual regression is
`build/bin/model1_video_test --raytrace-game-over-rom build/vr`.

GAME OVER is also classified as a screen-space foreground object, like the SEGA logo.
During live results its writer can change from the player's record to the still-world
record. Pairing it as scenery discarded its own rotation and used the camera's movement
instead, leaving smooth motion at almost the latest pose. Overlay pairing retains the
lettering's actual older pose regardless of its writer. The nonvisual regression
`build/bin/vr_local_host_test build/vr --game-over-rotation` runs live gameplay through
results and checks quarter/half/three-quarter rotation interpolation across 400 list pairs.
An optional picture-directory argument exports frames for manual inspection only.

VR's surface policies live in `src/games/vr/video.cpp`: banner lettering, road-marking
classification and depth bias, grandstand material remapping, car-paint/water reflection
classification, and replacement of the original stippled car shadow. The shared renderer
only applies the generic `object_effects::surface` result, preserving the flat-depth register
when biasing a drawn face. RT availability is a `video_traits` capability, enabled only by VR.
`build/bin/model1_video_test --raytrace-surfaces` checks surface exclusion without pixel comparisons.

With both ray-traced shadows and reflections enabled, the Medium tunnel's yellow
fixtures (material `0x363` in four track models) become local lights. The renderer
derives light positions from their submitted quads, retains up to 64 per viewport
batch, and traces distance-limited visibility rays with a 16-unit falloff. CPU,
SDL_GPU and Metal apply the same yellow contribution to visible surfaces and cars;
Half quality reuses local-light samples alongside shadow samples. Lights and blockers
must be submitted in the same viewport batch. Turning ray tracing off preserves the
previous tunnel appearance.

The cars' yellow sparks use 31 nonempty models from `280019` to `28e097`
(material `127`); `280004` is the empty frame and emits no light. The separate
orange/red backfire animation uses 16 models from `241664` to `24a313`, each with
120 individual triangular particles. With ray tracing enabled, each submitted
car-owned cloud contributes one local light at the particles' average position,
rather than one light per triangle. This bounds its cost and leaves room for other
lights in the viewport. The spark geometry and its normal rendering are unchanged.
Yellow sparks contribute one eighth of the tunnel/backfire light intensity, keeping
their spill visible without washing out the road and car. This per-source intensity
is applied on CPU, SDL_GPU and Metal, at both Half and Full quality.
`build/bin/model1_video_test build/vr --spark-lighting-rom` checks both model
sets against actual attract-mode and scripted game submissions without comparing
rendered pixels.

Tile-cache reuse is selected by each game's `tile_cache` callback: VR and SWA use revisions,
SWA ignores palette changes for its disabled layer 6, and Wing War keeps its cross-map starfield
and narrow scenes on per-frame redraws. VR's partial-HUD and row-span clearing optimizations,
SWA's separate above-HUD composition, and VR's Android simulation tracing are declared by
game traits/profiles rather than game-name checks in the shared machine.

Rebuilding the BVH and tracing at render resolution can be expensive. It only sees
geometry submitted in the same viewport batch: objects
the game never submits, direct screen-space geometry, and other batches cannot cast
or receive these shadows. Its hard edges and self-shadowing artifacts are experimental.
Other original stippled shadows remain. AO and soft shadows are not implemented.
With the option off, the normal renderer is unchanged.

The ROM-free BVH and raster checks are `build/bin/model1_video_test --raytrace-bvh`
and `M1_RT_SHADOWS=1 build/bin/model1_video_test --raytrace-render` after
`make build/bin/model1_video_test`. Local ROM-backed pit-start and scripted driving
frames were also manually inspected: cars, crew and tyres cast visible localized
road shadows. Scripted driving frames on all three courses were inspected after
removing the car's stippled shadow; the white road paint remains unshaded.

Profiling showed both BVH construction and per-pixel traversal were expensive. The
builder now computes triangle bounds and centroids once and builds large, disjoint
subtrees in parallel. Shadow rays reuse their light direction's inverse components;
the rasterizer skips receiver setup for polygons outside each row band and computes
the shadow colour once per span. These changes do not reduce shadow resolution or
remove casters. The row pool also handles the BVH build serially when only one thread
is available.

Up to four viewport-batch BVHs are retained between pictures. When the input count
and valid-triangle slots match, the renderer updates every triangle's camera-space
vertices, source and colour and refits the existing leaf and parent bounds. It
rebuilds when the input or validity changes, or when the refitted tree's normalized
surface-area cost exceeds twice its last build cost. Additional batches use temporary
trees. CPU tracing and the GPU's exported data use the same updated tree; moving
objects and camera changes are not assumed to be static.
In single 3x SDL_GPU Metal readback runs on an Apple M5 Max, Beginner race frames
7400-7500 with Full shadows and reflections measured `run_frame` median/p95 of
16.005/21.881 ms before reuse and 10.990/15.905 ms after. A separate instrumented
run refitted 50 of 100 sampled updates; changes in triangle validity or count
required rebuilds. These short runs include CPU work and exclude desktop presentation,
so results vary with scene and hardware.

Temporary profiling of the same Metal readback path at 3x, with both effects Full,
found median rebuild/refit times of 1.60/0.30 ms for Beginner frames 7400-7500;
the GPU fence wait was 3.76 ms median and includes queued GPU work and readback,
not just ray traversal. In that sample, 31 of 50 rebuilds followed changed triangle
validity and 19 followed changed input counts. The upper BVH levels now split their
disjoint subtrees in parallel as well. Across two paired runs, median rebuild time
fell from 1.61 to 1.43 ms for those race frames and from 1.59 to 1.44 ms for
bridge frames 10800-10850. Four- and sixteen-triangle leaves changed coincident-hit
selection and did not consistently improve these scenes, so leaves remain at eight.
These are short instrumented, scene-specific measurements, not GPU-only timings.

A prototype compacted visible receiver tiles and dispatched rays only for those
tiles, while retaining a full-screen composition pass. On the same machine and
race window, two paired runs with both effects at Half measured median `run_frame`
times of 7.765/7.759 ms without compaction and 7.966/8.059 ms with it. Full-mode
results did not show a consistent gain. The extra passes were therefore not kept;
the existing shader already avoids tracing pixels without receivers. These short
readback measurements do not establish results for other scenes or GPUs.

For SDL_GPU readback, the last completed ray-traced 3D result is reused when the
entire draw's polygons, spans, ray data, dimensions and quality settings are
byte-for-byte unchanged. It is still composited over the current CPU background.
Changed geometry or settings cause a fresh submission and readback. The shared
desktop texture path already avoids readback and does not use this cache.
On the same Apple M5 Max, two 3x Metal readback runs of Beginner frames 7400-7500
with both effects Full had mean `run_frame` times of 9.561/8.842 ms before and
6.664/6.122 ms after; p95 was 12.065/11.647 ms before and 12.077/10.274 ms after.
At Half, one run measured 7.854 ms before and 5.911 ms after. These short runs
include CPU work, benefit from repeated draws and exclude desktop presentation;
they do not predict performance on other scenes, render paths or GPUs.

On the local Apple M5 Max, `model1run`'s 201 scripted Beginner racing frames
4000–4200 at 4:3 had these `run_frame` times (interpreter, default row-pool size):

| Scale | Shadows off, p50 | Shadows on before, p50 / p95 | Shadows on after, p50 / p95 |
|---|---:|---:|---:|
| 1x | 2.150 ms | 17.724 / 19.227 ms | 10.779 / 11.717 ms |
| 2x | 2.692 ms | 38.167 / 41.770 ms | 30.673 / 33.926 ms |

Temporary per-batch timing in the same 1x scene put average BVH construction at
7.87 ms before and 1.60 ms after. The before measurements included that timing probe;
the final measurements did not. These numbers exclude host presentation and smooth
intermediate frames and are not guarantees for other scenes or hardware. Reproduce
the frame-time measurement with `make build/bin/model1run` and
`M1_SCRIPT=1 M1_SCALE=2 M1_RT_SHADOWS=1 M1_PROFILE_FRAMES=1 M1_CLIPS=4000-4200 build/bin/model1run --game vr build/vr 4200 0`
after preparing the local ROM regions. The profiler reports the mean, median and
95th percentile for `run_frame` in the selected clips; omit `M1_RT_SHADOWS` for the
unshadowed baseline.

### GPU prototype

The SDL_GPU and alternate macOS Metal 3D backends can trace these shadows in a compute shader.
The CPU builds or refits each batch's BVH and exports its nodes, ordered triangles,
light and perspective-correct receiver data along with the recorded polygons. After
the normal GPU passes identify the final solid polygon at each pixel, the shader
traces only that visible receiver and applies its shadow before the existing moiré
composition. SDL_GPU uses raw-buffer HLSL shaders compiled to SPIR-V, DXIL and MSL;
it can either read the result back to the CPU bitmap or write directly into the
shared renderer's texture. This is software BVH traversal in a GPU compute shader,
not hardware ray tracing. The CPU retains each batch's geometry and light so a
failed GPU draw can replay it with CPU shadows.
`M1_RT_SHADOWS=1 M1_RT_GPU=1 build/bin/model1_video_test --raytrace-gpu-batches`
checks per-batch data and the target/readback/CPU fallback routing without a GPU.
`make test-gpu-raytrace` uses an SDL_GPU device to check production shader ray
results against CPU BVH queries, including ignored faces and overlapping geometry.
The SDL_GPU shader tests the three BVH box slabs together, explicitly handling
near-parallel rays. In two alternating 3x Metal readback runs on an Apple M5 Max,
Beginner frames 7400-7500 with both effects at Full had `run_frame` median/p95
of 9.991/12.449 and 10.025/12.835 ms before this change, versus 8.242/10.140
and 8.138/10.361 ms after. These short runs include CPU work and exclude desktop
presentation; the result is scene- and hardware-dependent.

The alternate Metal shader also checks the shadow ray's box slabs together and
visits nearer BVH children first. In a 6x Wing War attract-mode readback sample
on an Apple M5 Max, with both effects at Half, mean GPU time fell from about
45 ms to 38 ms. This short sample excludes desktop presentation; the scene can
still be slow at this scale.

In the desktop game, **Display > Quality > Ray-traced shadows** and **Ray-traced
reflections** independently select Off, Half or Full. Both are needed for tunnel
lighting. Settings are saved and shared between local cabinets. They use the GPU
when the selected 3D renderer supports it. The environment variables
`M1_RT_SHADOWS=1` and `M1_RT_GPU=1` remain available for headless tools; a saved
desktop setting takes precedence.
Older combined ray-tracing settings migrate to both controls.

Half reuses one
shadow sample within a 2x2 pixel block of a single visible polygon, tracing
different polygon owners separately at boundaries. Shadows may look blockier or
lose small details. CPU fallback
reuses samples per polygon and raster worker, including overdraw, so worker
boundaries can require extra rays. The setting is saved and shared between local
cabinets. GPU pass overhead can outweigh the savings in some scenes. For headless
`model1run` tests, `M1_RT_SHADOW_RESOLUTION=full` or `half` selects the mode.
In single 3x SDL_GPU Metal readback runs on an Apple M5 Max, Beginner race
frames 7400-7500 with shadows enabled and reflections off measured `run_frame`
median/p95 of 8.358/9.421 ms at Full and 7.675/9.399 ms at Half. These short
runs include CPU work and exclude desktop presentation; results vary by scene.

If the selected backend does not support the prototype, shadows remain on the CPU;
with GPU 3D disabled, the CPU path is used as well. The alternate Metal backend is
still available with `GPU3D=metal` and draws back into the CPU bitmap. Other games
and the default renderer are unchanged without the opt-in.

For a headless measurement using locally prepared ROM regions:

```
make -j8 build/bin/model1run-metal
M1_SCRIPT=1 M1_SCALE=2 M1_RT_SHADOWS=1 M1_RT_GPU=1 M1_G3_NO_VERIFY=1 M1_PROFILE_FRAMES=1 M1_CLIPS=4000-4200 build/bin/model1run-metal --game vr build/vr 4200 0
```

On the same Apple M5 Max and 201-frame Beginner window, the 2x interpreter
`run_frame` median / p95 was 30.210 / 33.192 ms on the CPU and 6.114 / 10.971 ms
with the alternate Metal backend. Using `make build/bin/model1run-sdlgpu` and
substituting `model1run-sdlgpu` in the command measured 7.504 / 11.099 ms with
SDL_GPU's Metal readback path. These include recording, BVH construction, GPU
submission and waiting, but exclude host presentation. They are scene- and
machine-specific, and do not measure the direct-texture path. The alternate Metal
1x run measured 5.480 / 5.979 ms. Beginner frames at 1x and 2x and an Expert frame
at 1x were manually inspected, as were SDL_GPU's readback and direct-texture
outputs. The SDL_GPU Vulkan readback path also ran 4,200 scripted frames through
MoltenVK with the Khronos validation layer and synchronization validation enabled;
a 2x racing frame was manually inspected. This does not validate native Vulkan
drivers or Vulkan's direct-texture path. Direct3D shaders were compiled but not
run here; appearance and performance are not established for every scene or platform.

## Wing War ray tracing

Wing War uses the same viewport-batch ray tracer, with separate Off, Half and Full
settings for shadows and reflections. Both default to Off. Its gameplay object
callback excludes the background skies, including the credits' large sky mesh
(`483e5`), and the attract-mode 3D title logo from ray tracing
and suppresses aircraft shadow models in the traced world pass only when shadows
are enabled; reflections alone retain the original shadows. Mode and aircraft
selection, the stage-intro bracket/versus screen and their camera transitions
retain the original lighting, bypassing RT
without changing the player's shadow or reflection settings. Water receivers are
identified by their scenery model, palette entry and upward-facing normal. The
canyon river and desert lakes (both distant and detailed scenery), forest lake
and countryside stream (including its distant strip model), city-park lakes and
harbor/coast water use the shared
water reflection material. The desert tunnel's stepped pools use a separate
dark-blue material, restricted to its five pool models (two in desert scenery,
three continuing in the high scenery bank) and upward-facing surfaces.
Harbor water is recognised between y = -2 and its
gently sloped shorelines at about y = -1, including the separate palette entry
used under bridges; roofs sharing the water palette entry sit higher and are
excluded. In widescreen, the artificially extended ground
remains a receiver but is excluded from the BVH: its huge coplanar triangles
otherwise produce spurious water shadows and reflections. City, harbor and industrial ground plates at y = 0 or y = 0.15, plus raised road
paint, are non-casting decals, so overlapping ground layers cannot produce broad
false shadows. The desert's overlapping base terrain, flat
ground tiles and raised road paint use the same policy; rocks, trees, cliffs,
buildings and other elevated geometry still
cast shadows. Desert water faces are receiver-only: they remain visible, reflect
scenery and receive shadows, but are omitted from the BVH so overlapping water
layers cannot cast false shadows or reflect one another's dark undersides.
The coarse flat river backdrop intersects the detailed water and is likewise
receiver-only, preventing its underside from forming a dark band in reflections.
The continue screen's translucent searchlight beams are omitted from the BVH, so
they neither cast shadows nor appear as solid reflection hits.
The game-over hangar paints its diagonal light strips 1–3 cm above the floor;
these are decals too, so they no longer cast striped shadows across the floor
and the GAME OVER lettering.
Coplanar window strips and glazed facade artwork are also reflection decals when
reflections are enabled: only their traced geometry is lifted, so window and wall
hits no longer alternate colours. The waterfront building at ROM polygon `0x11b9cf`
also uses pens `0x22c` and `0x22f` for this artwork; those pens are restricted to
that model. Structural walls and roofs
remain shadow casters, and the original raster geometry is unchanged.
The renderer still only traces geometry in the
same viewport batch, and reflections and hard shadows are experimental; CPU
rendering can be very slow.

## Virtua Racing ray-traced reflections

Reflections use the **Display > Quality > Ray-traced reflections** setting.
In headless Virtua Racing tools, use `M1_RT_REFLECTIONS=1`;
`M1_RT_GPU=1` selects GPU tracing, otherwise the CPU is used. A saved desktop
setting takes precedence. If the selected GPU backend cannot trace, the CPU fallback
can be very slow.

Half reuses one
reflection sample within each 2x2 pixel block of a single visible polygon, while
different polygon owners at a block boundary are traced separately. It can reduce
reflection detail and produce blockiness. CPU fallback reuses samples per polygon and raster worker, including
overdraw; worker boundaries can require extra rays. GPU pass overhead and small
or fragmented reflective surfaces can limit or outweigh the benefit. The setting
is saved and shared between local cabinets. For headless `model1run` tests,
`M1_RT_REFLECTION_RESOLUTION=full` or `half` selects the mode.
In single 3x SDL_GPU Metal readback runs on an Apple M5 Max, Beginner frames
7400–7450 measured `run_frame` median/p95 of 8.154/9.248 ms at Full and
8.182/11.728 ms at Half; bridge frames 10800–10850 measured 11.564/16.235 ms
and 8.774/9.812 ms respectively. These short runs include CPU work and exclude
desktop presentation, so they do not establish a general speedup.

The same per-viewport BVH carries a colour for each triangle. On identified water
and painted car faces, the rasterizer reconstructs the perspective-correct position
and camera-facing normal, reflects the camera ray, and finds its nearest BVH hit.
The hit colour is mixed into the surface, more strongly for water than car paint.
The surface's own face is ignored and the ray origin offset to reduce self-hits.
Unlike shadow receivers, reflection receivers need not face the light. The GPU
compute paths trace only the final visible face; CPU replay traces while rasterizing.

Rival cars use separate livery and distance-detail models, including in attract
mode. Their coloured paint materials are recognized only on bodies from the
rival model table; tagging shared white trim alone does not cover the main paint.
Tyres and dark chassis materials remain nonreflective. The nonvisual regression
`build/bin/model1_video_test --raytrace-vr-car-reflections-rom build/vr` checks the
15 rival records across all body-detail table entries using the local ROM regions.
Player paint classification follows every livery body descriptor, including the separate
cockpit nose. The livery models have corresponding faces; the red reference identifies
painted faces independently of their current material, so sky-blue paint and accents
reflect even when an accent shares a material with non-painted chassis. Other car-owned
models, including separate wheels, are not reflection receivers. The ROM regression checks
all eight liveries and their body faces, including shared-material chassis exclusions.
The upper cockpit nose uses a car-relative up vector as its reflection shading normal:
the coarse arcade polygon otherwise reflects the road where nearby bodywork reflects
overhead scenery. This is a deliberate smooth-body approximation, not a geometry
change; shadow normals and all other surfaces retain their original face normals.

Car bodies and wheels retain the arcade flat-depth sort, with a same-car
occlusion correction shared by CPU and GPU rendering. Where projected parts
overlap, separating face planes establish their back-to-front order, preventing
long body panels from covering a nearer tyre in attract-mode close-ups.
Overlapping faces within each model retain their original order. Ambiguous pairs
add no constraints; a cycle leaves that car's original ordering intact.
Other cars, scenery, shadows and foreground overlays are not regrouped.
This applies with reflections Off as well.
A road face's flat key can also sort it after a car resting on it: keyed by its
far end, a face ending under the car painted over the body panels and shadow,
leaving only the wheels and wing. Such a scenery surface now moves earlier, just
ahead of the first overlapping car face lying on the camera side of (or on) all
of its corner-triangle planes. It passes only faces it cannot cover and stops at
the first face that might lie behind it, so a few cases remain unchanged, such as
another car's shadow on differently sloped road.
The nonvisual `--object-part-order` video test covers near/far tyres,
both sort paths and excluded objects; appearance is checked manually.
VR's car records, model tables and reflection-material rules live in
`src/games/vr/video.cpp`. Its `video_traits` callback identifies occlusion groups;
its object and surface effects classify reflection materials and tracing
exclusions. The shared renderer only consumes that metadata and performs the
geometry ordering and tracing; other games do not opt into these VR treatments.

For reflections, GPU BVH traversal visits nearer child bounds first and skips
branches beyond the closest hit; equal-distance hits retain the original traversal
order. Reflection-only batches with no reflective receiver skip BVH construction
on both CPU and GPU paths. On an Apple M5 Max, a 3x SDL_GPU Metal readback run
with reflections alone over scripted alternate-course frames 4000–4200 measured
`run_frame` median/p95 of 8.159/9.700 ms before and 7.505/8.795 ms after. This is
one scene and excludes desktop presentation; performance varies by scene and GPU.

The Beginner river uses upward-facing course geometry with palette entries
`259`–`25b`, `275`, `277`, and `278`; Expert's water uses `2bb`–`2be` and
`315`–`317`. The
car receivers use the game's car-body model tables and paint materials rather than
all car-owned parts, excluding the separate wheels and shadow. This classification
is experimental and may miss other water or paint variants. Only geometry submitted
in the same viewport batch is reflected, including road-marking decals; the 2D sky,
HUD, and objects the game did not submit are not reflected. A miss
leaves the original colour. Visible hit faces use their rasterized colour; faces
culled before shading use an approximate palette colour. Visible detail depends on what
the reflected rays hit. A back-side hit on a
single-sided surface stays opaque and uses a dark neutral underside, so water
below a bridge does not show the road's
top material. This approximates undersides absent from the original mesh;
explicitly two-sided faces retain their shared material. Reflections do not trace
multiple bounces or use hardware ray tracing and can show self-intersection,
visibility, or colour artifacts.

## The approach

Virtua Fighter (1993) runs on Sega's Model 1 board. Its game logic is a program for the main CPU, an NEC V60. Around
that CPU the board has a Fujitsu MB86233 geometry DSP (the TGP), a polygon rasterizer, the System 24 tile chip for the
2D layers, an I/O board, and a sound board (a 68000, two MultiPCMs and a YM3438).

**The V60 program is statically recompiled.** The port never ships any of the game's code. It ships an address map,
`assets/games/vf/vf_map.txt`: where the program's functions start and where its indirect jumps and calls lead, addresses only.
When the game starts, it reads the V60 program from the player's own `vf.zip`, walks the code from those addresses and
turns it into ARM64 or x86-64 code with SLJIT (`src/rt/analyse.cpp`, `src/rt/native.cpp`). That takes about 30 ms.
The map was made from coverage runs (scripted fights, attract mode, the ending), and if anything goes wrong the game
falls back to the interpreter.

There are two forms of the recompiled code:

- **At start-up (the release build, `make native`).** Control flow is native code. The instructions the game spends
  most of its time on (byte moves, bit tests, branches, and the run loop's cycle and interrupt check, together about
  80% of what runs) are emitted as machine instructions. Every other instruction calls MAME's handler for it.
- **Ahead of time, to C++ (`make rec` or `make <game>-lockstep`, for development).** `tools/recomp/v60recomp` and `emit.py` write one C++
  function per V60 function. Each instruction's operands are decoded at build time and MAME's handler body is pasted in
  with them, so about 99.5% of the instructions (25,823 of about 25,960) become straight-line C++; the rest (bit-string
  instructions and a few addressing modes) still go through MAME's handler. This build needs the ROM, so it stays on the
  developer's machine.

Both keep the interpreter's exact cycle counting and interrupt timing, so the rest of the board sees the same CPU.

**Virtua Racing's static-recompile pipeline is experimental.** It is the same pipeline as VF's (every game's
targets come from one Makefile template; its coverage runs are listed in `src/games/vr/game.mk`). `make vr-static` first runs a scripted VR
coverage session against the interpreter, analyzing attract mode and a driving sequence with wheel sweeps,
acceleration, braking, and gear changes. It builds `vrrun-static` (`model1run` with the generated C++ under `build/`
linked in); run it with `M1_REC=1` to use the generated table. `make vr-lockstep` compares the interpreter and generated-code runner and
fails on the first interpreter fallback, reporting its address and frame. Missing entries are written to
`build/cov/vr/runtime_entries.txt` and included in the next generated map. Lockstep also compares CPU registers,
battery-backed and work RAM, and rendered frames. `vr-lockstep` runs both the default Beginner script and an
alternate Expert-course script, checking the course label as well as the track-select, starting-grid, active-race,
and course-results transitions. Coverage also includes a Medium-course script, all four view buttons, test-menu
entry/exit, and the Beginner second-credit race followed by attract rankings. The checkpoints use the state
byte at `0x501138`, dispatched by the ROM at `FE1C7D`: results/game over is state `0x1c`, not attract rankings
(`0x03`). Neither course-dependent cameras, the unrelated changing mode byte, nor a render-dependent
polygon-count range identifies results reliably.
`assets/games/vr/vr_map.txt` contains the address-only map used by the desktop host. Both `make vr` and
`make vr-native` now build startup-native execution, and release packages use `vr-native`. `--interp` retains
the interpreter option. `make vr-native-lockstep` verifies native execution against the interpreter on the
scripted scenarios (with `model1lock --native`, which has no generated C++ in it). This is still scripted
coverage, not broad release validation. The `qualifying` scenario covers an EASY Beginner five-lap finish
and ranking-name entry: it selects the difficulty through the test menu, drives with wheel/pedal/shift
inputs, confirms `SDK`, and verifies the first-place ranking's name and finishing time in battery RAM
before returning to attract rankings. It never patches the ROM or injects a finishing race state.
The shared script API lets this driver read the reference machine; lockstep applies the resulting controls
identically to the interpreter and native machine. A focused ROM-backed test also checks the saved entry
after reset and reboot. Medium/Expert qualifying finishes and default-difficulty finishes are not covered.

**The rest of the board is MAME's code.** The TGP runs its own program on MAME's MB86233 core. The rasterizer, tile
chip, sound chips (MultiPCM, the 68000 via Musashi, the YM3438 via ymfm) and the I/O board's Z80 and EEPROM follow
MAME. They were brought into a standalone runtime (`src/machine`) without the rest of MAME: one machine, no device
framework, no drivers for other games. At 1x and 4:3 the picture is MAME's, pixel for pixel.

**The host is new.** `src/host` is an SDL 3 program: the window, keyboard and pad controls for both players, an in-game
menu (RmlUi), saves, the first-launch file picker, and the parts that go beyond the arcade:

- **Render scale.** The 3D is drawn at 1x to 6x the arcade's resolution. Above 1x the polygon fill is MAME's filler
  rewritten to sample at pixel centres, so neighbouring polygons share their edges without cracks.
- **Smooth motion.** VF's logic runs at 30 Hz. Above 1x, each picture is drawn for a moment between the last two game
  frames: every object's matrix is blended with its match in the frame before, paired like a diff of the two display
  lists. Camera cuts and objects that can't be paired aren't blended. The game itself runs untouched; the picture is a
  game frame behind. VR draws at 30 Hz too, but its wheels change model as they turn and its trackside reuses
  models along the track, so guessing pairs by model and place put tyres between cars. Instead the game's own memory
  says what each part is (`draw_records`): as the CPU writes a matrix into the display list, the register holding the
  record of the thing drawn (a car) and the camera in RAM are read. So a car's parts pair with its own parts, the
  track is where the older camera saw it, and a wheel that changed model moves with its car. The SEGA logo is drawn
  the way the track is but without the camera, so a "world" part that stays in its place on screen while the camera
  moves is blended on screen instead. Each car part then follows a
  curve that keeps its speed from one game frame to the next, since the game's own steps are uneven. The camera turns
  unevenly too: in a bend about 0.5 degrees a game frame, then 0.06, so the road's lines jerked sideways. Its turn is
  smoothed with an alpha-beta filter, held within a degree of the game's, and the whole 3D picture is turned about the
  eye to match, so cars and track stay together. A camera turn over 25 degrees or a jump over 8 units is a cut.
  Some views sway the camera about 3 degrees back and forth each game frame while keeping the car still on screen
  (the attract drive past the bridge, the in-car view); smoothing that sway moved the car instead. When the camera
  swings back by more than a degree, it follows the game's own turn for 8 game frames, then the filter goes on from
  the camera's speed at that point rather than the swing's (from the swing's, as the camera slowed the smoothed turn
  ran up to a degree ahead and every car slid across the screen). Within a game frame the picture turns evenly from
  one smoothed turn to the next: a curve through them at the filter's turn speeds sped up and slowed, now ahead, now
  back, 15 times a second. A car the camera follows moves as unevenly in the world as the camera turns (after the
  bridge every car does), so with the turn smoothed it went now ahead, now back on screen; each car whose direction
  from the eye goes at least as evenly as the game drew it as turned with the smoothed camera is left as drawn (eased
  in and out over a few game frames) while the rest of the picture is turned.
  The Live Monitor's trackside cameras also change zoom. Leaving that at 30 Hz while blending
  their matrices made shots such as HOME STRAIGHT appear to vibrate. Zoom now follows the same
  frame pair and fraction, matched by viewport and projection translation so the minimap and
  commentator retain their own projections. A projection with object-specific zooms is left alone,
  as are camera cuts and the original 30 Hz rendering.
  VR's sky scroll alternates between the current position and the average of two game frames.
  The port keeps the half-pixels that average drops and calculates the next horizontal scroll from the game's RAM,
  so the sky moves between those positions at render resolution instead of extrapolating whole-pixel steps.
  At 1x and 4:3 the tile layer is unchanged. Running VR's logic at 60 Hz instead isn't possible: it waits for two
  vblanks a frame by design, and its timing (the attract mode, the race clock) counts game frames.
- **Widescreen.** In fights the 3D view opens out to the sides and the stage sky is drawn from its whole panorama. The
  title and player select get painted side columns, drawn for this port.
  VR's selection screens continue their own 64x32 brick pattern into the sides instead of wrapping
  hidden tile-map columns, which contain mismatched joints, stray blue tiles and duplicate course artwork.
  The original 4:3 picture is unchanged.
- **Antialiasing** (an edge filter, or 2x/3x supersampling), scanline and CRT filters, and hi-res stage skies built
  from the game's own panoramas.
- **Pacing and a load governor.** The game runs on its own clock, trimmed to keep the sound queued. If a machine can't
  keep up, the governor turns off antialiasing and then lowers the render scale.
  Returning to the foreground or a wall-clock gap over half a second resets the game clock, pacing averages,
  and queued audio, so waking from sleep does not fast-forward through missed time.
  `M1_HIDDEN=1 M1_QUIT_AFTER=240 M1_EVENTS_AT=80:sleep,160:sleep M1_TRACE=/tmp/resume.log build/bin/vr`
  exercises two simulated one-minute gaps without displaying a window.
  Wake recovery also closes and reopens the default playback device, restoring volume and the
  menu's pause state. Both desktop hosts watch queued samples: two seconds without consumption
  while playing reopens a stalled device, and a failed open is retried every two seconds.
  Routine clock-gap and resume notices are quiet by default; set `M1_AUDIO_DEBUG=1` to print them.
  Playback stalls and device-reopen failures remain visible without the flag.
  `make test-host-audio` checks stalled playback, consumption, volume, pause and retry with SDL's
  dummy device. `M1_EVENTS_AT=80:stall` checks recovery in the single-cabinet host without an unstall event.
  macOS wake detection uses `mach_continuous_time`, which advances during sleep even when SDL's
  game clock does not. A gap over half a second restarts playback in both desktop hosts, including
  while the menu is open, without depending on a mobile foreground event or a stalled queue.
  The `sleep` test event advances only this wake detector, leaving the game clock and audio queue
  alone, so it also covers silent playback that still consumes samples.
  A real Mac sleep barely shows up in that clock: a SWA trace saw a 30-second sleep as a 2-second gap. After
  waking, the sound device stalled for about 7 seconds, and the game waited for it. Then, for about 2 seconds,
  it took sound faster than it played it. Each frame run to keep it fed also moved the game clock on, so the
  game ran at three times its speed. Such catch-up frames are now limited to the sound's slack (3 frames)
  ahead of the clock. That allowance recovers at the 1% trim's rate, so the device gets a moment of silence
  instead. `M1_EVENTS_AT=400:gulp` simulates that device for 2 seconds; the trace's last column, `queued_ms`,
  shows the sound queue.
  On Android, a screen-off EGL reset previously disabled direct 3D texture sharing even when SDL's
  Vulkan device survived, forcing GPU readback for every picture. The host now rewraps the shared
  textures when the Vulkan device is unchanged; other resets retain the readback fallback. On a
  Pixel 9a, two screen-off cycles restored sharing, and the user reported normal performance and
  correct graphics after both.
- **Scene sync.** VF builds a new scene over several frames. The host holds the last complete picture until the new
  3D has settled, so scene changes don't show half-built frames.

**Title-specific code is separated from the shared board.** `src/games/game.h` defines what a game gives the shared
code (its profile, I/O profile, video traits, TGP HLE, gameplay hooks and scripted play), and each game's folder
registers its own at start-up (`src/games/<name>/game.cpp`); the shared code looks a game up by its short name and
names none, so a new game is a new folder. The build works the same way: each game's `src/games/<name>/game.mk`
gives its name and settings (whether its desktop build links the generated C++, its coverage and lockstep scenarios),
and one Makefile template makes the same targets for every game: `<name>` and `<name>-native` (the desktop and
release builds), `<name>-regions`, `<name>-coverage` (the recompile's hints in `build/cov/<name>/`), `<name>-static`,
`<name>-lockstep` and `<name>-native-lockstep`. VF's ROM-set loader, TGP HLE driver, and recompiler map live under `src/games/vf/` and `assets/games/vf/`.
The TGP command table, VF collision bounds, and list-handling state are owned by that driver; common TGP operations
remain in the shared machine. VF's gameplay patches, character/random-fighter state, secret-icon rendering, and
per-frame hooks now live in `src/games/vf/gameplay.cpp`; the shared frame loop and backdrop hashing use generic
callbacks. Host and tool code now reaches VF-only operations through the `game::vf::gameplay` interface rather than
through the shared machine API. That module is no longer part of the machine class (no friends, no VF members): it
works through the machine's public interface for games (the program ROM it patches, RAM, tiles, characters, colours
and its own `game_state()`), as does VF's TGP HLE table through the public TGP operations, FIFOs and matrix. The shared machine retains the real/stand-in I/O board, raw input registers and EEPROM
storage; the VF-specific EEPROM layout, coin settings and GAME ASSIGNMENTS schema live in the VF gameplay module.
The fight-camera test and title/select backdrop fingerprints for widescreen handling are also owned by the VF module;
the shared renderer consumes its screen-name and scene-width callbacks while retaining the generic drawing and scaling.
What the shared video code needs to know about a game's own data comes from `game::video_traits`
(`src/games/*/video.cpp`): whether to blend the 3D between game frames, which polygons are scenery for the shadow fix,
the stage skies' ROM records and the camera RAM their smooth scroll reads, and texture blocks the game leaves unset.
VF fills them in; VR leaves them empty, so the machine holds no game's addresses.
Virtua Racing has its own I/O profile: digital labels and bit positions, analog channel names, neutral values, and
default host-axis mappings. The shared I/O board models the ADC channels and secondary analog bank; analog values can
be supplied to the headless VR runner with `VR_WHEEL`, `VR_ACCEL`, and `VR_BRAKE` when the optional Model 1 I/O-board
ROM is available. The SDL host now builds as separate `vf` and `vr` executables; the VR binary loads the VR region
directory, has its own settings/save directory, and exposes VR-profiled shift, steering, and pedal controls without
showing VF's arcade settings or cheats.

The host maps pedal trigger travel onto the arcade calibration ranges: `0x38` to
`0xc0` for the accelerator (`FE67D4`) and `0x38` to `0xa0` for the brake (`FE683E`).
Using the full ADC byte range instead made the game saturate before the trigger
reached its end. Keys remain digital; analog trigger samples use the calibrated
ranges. A ROM-backed test sends independent partial trigger
values through SDL and executes the game's pedal calibration to check the result.

VR's TGP track, collision, and vehicle-operation handlers are in
`src/games/vr/tgp.cpp` (`game::vr::tgp_track_hle`, which owns their state), while the shared machine keeps common TGP
operations and dispatch. VR runs its real TGP program, so they wait for a VR HLE table; VF's table, which never sends
them, leaves them out. Both hosts read the player's
MAME set at launch through one Model 1 loader (`src/machine/model1_romset.cpp`: the zip reader, the CRC checks, the
CPU and I/O boards' ROMs), each game giving only its own ROM table (`src/games/*/romset.cpp`). The development
regions are built the same way: `tools/romset.py` has the board's ROMs and each game's table is
`tools/games/*/romset.py` (picked by `--game` or the zip's name), and `make test-romset` checks the two loaders agree.
The desktop host (`src/host/main.cpp`) is shared by both games and has no game checks: each executable links one
game's `game_host` (`src/host/game_host.h`, implemented in `src/games/*/host.cpp`), which gives the ROM set, the
control profile (`src/games/*/controls.h`: action labels, key and pad defaults, start bits, analog keys; the shared
`src/host/controls.h` has only the directions, Start, Coin, Menu and nine button slots, which each game names, VF's
Guard to All three and VR's pedals, with their own `settings.ini` names), the game's
own settings, its menu pages, and boot, menu-close and per-frame hooks. VF's arcade settings, cheats, title/select
screens (`src/games/vf/art.h`) and secret icon live in VF's host; VR's host gives only its ROM set and controls.
The few work RAM addresses the shared code reads (the camera pointer that marks the end of the boot, and the game's
mode byte and its test-menu value) are in each game's `game::profile`, and the host's trace asks the game for its own
columns. The headless tools (`model1run`, `model1cov`, `model1lock`, `model1script`) are one binary each for every
game: `--game vf|vr` picks it (or the regions folder's name, `build/vr`; with neither, they ask), the game's scripted play, lockstep checks
and script bots (`mash`, `brawl`, `fight`) come from `src/games/*/script.cpp` (`src/games/script.h`), and the tools'
own extras for a game (VF's widescreen pictures, cheats, panoramas, select icon) from `tools/games/*/tool.cpp`
(`tools/tool_game.h`, registered the same way). The test and tuning variables are `M1_*` for every game. Each desktop executable still links one
game's host and, for a static build, one game's recompiled table; the generic tools link none, and each game has
`<name>run-static`, `<name>lock-static` and `<name>script-static` with its own. The entries the recompiled code falls
back to the interpreter for are noted in `build/cov/<name>/runtime_entries.txt` and go into that game's next recompile.
The **Package release** workflow (`.github/workflows/release.yml`) runs when a GitHub release is
published, builds VR and SWA from that release's tag for macOS, Windows and Linux, and attaches
all six archives to the release. Each platform verifies that both packages exist before storing them.
The packaging scripts, `tools/mac/package.sh`,
`tools/win/package.sh` and `tools/linux/package.sh` (which runs `tools/linux/container.sh` in Valve's Steam Runtime)
take the games to package (all by default), build SDL3 and FreeType from the checked sources `tools/release/deps.sh`
fetches, and write `build/<os>/<game>/<File>Recomp-<os>`; each reads a game's settings from
`tools/games/<name>/release/game.sh` (its title, file names, which build ships, icons, READMEs, and the Linux
launcher kept next to it); each package gets the shared `assets/ui` and `assets/fonts` and only that game's
`assets/games/<name>`. The Linux package (`<File>Recomp-linux.tar.gz`, `-deck` until v1.3.2) is one x86-64 build
made in Valve's Steam Runtime, so it runs on SteamOS on the Deck as well as on other current distributions. Whatever is only one game's sits under its own folders, even outside the program: VF's
select-icon renders (`tools/games/vf/select_icons`, into `assets/games/vf/select_icons`), its hi-res skies and
widescreen sides (`assets/games/vf/backgrounds`; the host only looks for skies when the game's `video_traits`
lists some. VR normally draws its live tile sky, but uses its reconstructed panorama when
Background filter is Smooth above 1x; replay uses the same filter). Each game's `romset.cpp`
registers its set with the shared loader too, so `tests/romset_test` finds a game's set by name. The shared video code says "scenery" and "a moving model's shadow" for what VF calls stages
and fighters (`video_traits::scenery_polys_end` sets where a game's scenery polygons end), and the build flags are
`M1_NATIVE` and `M1_GPU3D_METAL` / `M1_GPU3D_SDL`.

**The GPU renderer.** Since v1.1.11 the 3D can also be drawn on the GPU (Display > 3D renderer): Metal on a Mac,
SDL_GPU compute on Windows (Direct3D 12 or Vulkan) and Linux / Steam Deck (Vulkan). The goal was the CPU renderer's
picture exactly, not an approximation of it:

- **Draw order as depth.** Model 1 draws its polygons in a sorted order, with no depth buffer to hand to a GPU. So the
  GPU isn't used as a normal triangle rasteriser: a compute shader fills the polygons' rows itself, and for each pixel
  the last polygon in the game's order wins (an atomic maximum of its place in the list), as on the CPU.
- **The same arithmetic.** Each edge's crossing is worked out as the CPU does it, each step rounded on its own.
  Matching that on every platform took care: GPU division isn't correctly rounded, so divisions are done in integer
  arithmetic; shader compilers fuse multiply-adds, so nothing is fused; and float-to-integer conversion copies x86's.
- **Checked, then trusted.** Over the attract and fights, at several scales and shapes, on Metal, Vulkan and
  Direct3D 12, the GPU's pictures are the CPU's: 100%, no pixel different. The game repeats a small version of this at
  every start: a test picture drawn both ways, then its first pictures of a fight. A difference, an error or a
  missing driver, and that run uses the CPU. Auto (the default) then uses a working hardware GPU,
  including in Virtua Racing's solo/split-screen host. Software GPU drivers use the CPU renderer instead.
  Startup readback timings do not select the renderer: they can overestimate hardware GPU cost.

## How it was checked

Nothing was taken as working until it was measured. These checks run on every change that touches the game:

- **Lockstep against the interpreter.** `tools/model1lock.cpp` runs two machines side by side, one on MAME's V60
  interpreter and one on the recompiled code. It compares every CPU register after every scanline and the RAM after
  every frame. Standard runs are 18,000 frames (five minutes of scripted fights), for both the start-up and the C++
  forms. The first difference stops the run and says where.
- **Frame and RAM comparison with MAME.** Reference pictures are taken from MAME offscreen. The port's headless runner
  (`tools/model1run.cpp`) renders the same frames: attract mode matches MAME pixel for pixel, with both the interpreter and
  the recompiled code. These checks need the ROMs, so the script that makes the MAME references isn't in this repo.
- **Scripted, headless runs.** `tools/model1script.cpp` plays input scripts with no window: the operator menus, scripted
  fighters (random presses, or real moves and combos), a full ladder to the ending and name entry. It records clips
  with their sound, logs each frame's inputs, and dumps or pokes RAM to find the game's variables. Bugs were reproduced
  as scripts before they were fixed.
- **GPU against CPU.** From 2x the picture is put together on the GPU. A check draws the same pictures both ways and
  requires them to match pixel for pixel at every scale and shape. At start-up the game runs a small version of the
  same check on the player's own renderer (Metal, Direct3D, OpenGL or Vulkan).
- **Where MAME is wrong.** MAME is the reference, but not the arcade. When they disagree, cabinet footage and photos
  decide. In name entry, for example, MAME draws half the wheel's letters black, while cabinet captures show them blue
  and red, so the port departs from MAME there on purpose. The commit says why, and the MAME check is expected to differ
  on those frames.

A typical commit message ends with the check results, such as "model1lock 18000 identical both modes; MAME 120/120 both;
GPU check 0 differ at every scale/shape".

## Working with AI

The recompiler, runtime, host and tools were written with Claude, through Claude Code. In practice the work went like
this:

- **A person directs, tests and decides.** The human side was QA and play-testing on real machines (Mac, Windows, a
  Steam Deck), deciding what the port should do (where to stay arcade-exact, where to add a setting), checking footage
  of the real cabinet, and reviewing what went out. Many fixes started as "this looks wrong at 4x" or "the bushes
  jump", and the AI's job was to find out why and prove it.
- **Agents in parallel, all headless.** Several agents worked at once on separate problems. Each had its own build
  and data folder and ran the game hidden (`M1_HIDDEN=1`, no window, no Dock icon) through the headless tools. They
  never opened a visible window on the machine the person was working on.
- **Measure, don't assume.** Claims had to come with a measurement: a lockstep run, a pixel diff, a frame trace
  (`M1_TRACE`), a timing. Several plausible fixes were reverted when the numbers didn't support them.
- **Memory in the repo.** AI sessions don't remember each other, so the knowledge lives in writing. Commit messages say
  what changed, why, and how it was checked. A private notes file holds findings, dead ends and open questions. A new
  session reads those first instead of rediscovering them.

The AI wrote nearly all the code. A person decided what was right.

## Problems worth knowing about

- **Fighters' hair on the floor** → MAME's old high-level simulation of the TGP gets some geometry wrong → the TGP now
  runs its real program, and the port requires the ROM that contains it.
- **Dotted lines along the ring's edge at 4x** → MAME's filler rounds vertices to whole pixels, leaving gaps between
  polygons → above 1x, edges are sampled at pixel centres from unrounded positions. 1x keeps MAME's filler.
- **Every button did the wrong move** → the game's bits are punch, kick, guard in a different order than assumed →
  checked against the game's own input test.
- **Wolf's sky had a hard line under the clouds at high scales** → the game streams a dithered row over the
  panorama's top that the hi-res sky didn't take → the hi-res sky takes that row too.
- **Name entry's letters black** → the colour blocks the game reads are never set, in MAME or in the port → coloured
  as on the cabinet, only for those letters.
- **Widescreen select showed 4:3 between bars for player 2 or a challenger** → the select has three layouts and only
  player 1's was recognised → each layout gets its painted sides.
- **Half-built scenes and flashes at scene changes** → VF takes down and builds scenes over several frames → scene sync
  holds the last whole picture until the new 3D's polygon count settles (at most 12 frames).
- **Smooth motion stuck at 60 pictures a second after a run of scene changes** → the governor counted deliberate holds
  as missed pictures → it now judges only steady play.
- **Frames raced after a slow moment** → the lost time ran as frames back to back → no more frames per pass than the
  screen's pace; the rest is dropped.
- **Sound gaps under Wine** → its device runs about 5% slow and the queue overflowed → over 300 ms queued, the game
  waits for the sound instead of dropping it.
- **Sarah's stage looked flat under the fighters** → the game pulses a light from below on her stage, setting its
  length as well as its direction, and MAME (and the port) normalised every light vector, so the undersides stayed one
  shade → a light pointing up (only that one) keeps its length, as the Model 1's geometry uses it, and the undersides
  pulse with the floor as on the cabinet. Every other light is unchanged.
- **A GPU picture that wasn't the CPU's on another platform** → a GPU's division, fused multiply-adds and
  float-to-integer conversion each differ from the CPU's → integer division, no fusing, x86's conversion, and a
  self-test at every start (see above).
- **Players' setups** → portable mode (a `portable.txt` beside the program keeps everything in its folder) and a ROM
  folder of the player's own (`--roms`, `M1_ROMS` or `roms_folder` in `settings.ini`), only read, so an update can't
  touch it.
- **SWA's asteroid-field attract drawn at 30 pictures a second** → smooth motion fits the camera's move between two
  lists to the parts' places. The rotation came from 30 Newton steps on their covariance, and each step only halves a
  large value. SWA's places are tens of thousands of units, so the "rotation" still had entries around 13. Every part
  then missed the fit by many times its depth, and from frame 6143 nearly every list was taken for a camera cut and
  shown unblended (1,414 cuts in 12,000 frames) → the covariance is scaled to about 1 first, with up to 60 steps.
  SWA now has 74 cuts, all real view changes. VF's 75 cuts are unchanged; VR matches by records and never fits.
- **Seams, slabs over the trench and cracks on SWA's Death Star surface (around TIME 150)** → the surface is a list
  of cells around the camera, and the list changes order as the camera crosses into the next cell. Pairing in order
  matched dozens of cells with the wrong cell, or with none. That spoiled the camera fit, and each mispaired cell was
  drawn at its own wrong place → each slot is now re-paired with the copy of its model that the camera's last move
  carries closest to it. A new cell (or one still mispaired) moves with the camera. Every cell that follows the
  camera blends with one shared rigid move, so neighbouring cells stay joined between lists. The fit is refined on
  those cells, weighted by 1/depth², so the near surface fits, not the scenery 100,000 units away. A pair counts as a
  ship only if it moves less than 0.6 of its depth and isn't scenery. The first picture of a pair now fits the
  previous pair's move first, so it pairs the same way as later pictures. The faint dotted lines that remain also
  show unsmoothed: they are the arcade's own. VF and VR are unaffected.
- **Full trench draw distance appearing during the entry descent** →
  D547F starts drawing its ten-row grid while the ship is still descending. The renderer's extra
  rows now wait until the entry view reaches its level-flight depth (Y = -512, with one unit of
  tolerance for floating-point movement), rather than starting with the drawer. This is a depth
  check, not an attract-frame timer. The `--swa-trench-distance` regression (also in `--swa-ships`)
  checks that the early entry picture matches Arcade, no extra rows appear above that depth,
  and every sampled level-depth grid gets the extra rows with Full only.
- **Flashing on the right side of the exterior launch ship (attract, smooth motion)** →
  stationary camera anchors were also receiving the Death Star surface's open-step repair.
  That added faces across intentional gaps between the ship's engines, which flashed as the
  view moved. Camera anchors now stay out of that repair without changing their motion fitting
  or the surface blocks' gap filling. `--swa-launch-flashes` checks transient right-side pixels
  at 4:3 and 16:9; it also runs in `--swa-launch` and `--swa-ships`.
- **Stiff motion at the start of the exterior X-wing launch shot (attract, smooth motion)** →
  this is the grey exterior shot after the blue hangar, not the hangar's orbit. Its stationary
  exterior model (`0x116482e`, drawn by EECAB) now anchors the camera too. Without that reference,
  the slowly launching fighter near the eye was within the camera-fit tolerance and was blended
  as scenery, from a predicted older position instead of its actual one. The `--swa-launch`
  regression checks the first moving frames as well as the rest of the shot, at 4:3 and 16:9
  with LOD on and off: 898 pictures and 13,470 fighter parts per combination, no false cuts or
  unblended parts, and every part starts at an actual older pose. LOD-off checks also run in
  `--swa-ships`. The intentional cut into the shot is left unchanged.
- **The X-wing moving strangely while leaving the hangar (attract, smooth motion)** →
  the hangar's stationary model now anchors the camera, rather than fitting its move from the ships.
  The camera passes alongside the hangar origin: measuring the move against its Z alone invented cuts
  when Z approached zero. An anchored camera now uses the origin's full distance from the eye.
  Paired ships keep their actual older transforms instead of being moved as stationary scenery when
  their own movement happens to fall within the camera-fit tolerance. Finally, a folding wing's axis
  scaling through almost zero does not establish a turn; its numerical direction flip had left the wing
  unblended for a game picture. The `--swa-hangar` regression checks 2,122 interpolated pictures per
  aspect/LOD combination (4:3 and 16:9, LOD on and off): no false cuts, no unblended X-wing parts, and
  every paired part starts at an actual older pose. The LOD-off checks also run in `--swa-ships`;
  shared video tests cover a side-on anchor, independently moving copies and a folding axis.
- **The Death Star lurching during the attract approach (around TIME 170, smooth motion)** →
  its three globe parts share one origin, so their positions alone cannot determine the camera's turn.
  Fitting the moving ships instead invented 75 cuts over the two sampled approaches; carrying the older picture
  into each false cut made the globe move unevenly. Its stationary models now supply the camera's turn from
  their axes and the shift from their origin. Moving ships cannot override that known camera with a cut vote,
  nor pull the fit away from it during the close-object refit. Genuine camera cuts still use the turn and shift
  guards. The `--swa-globe` regression (also in `--swa-ships`) checks both approaches at 4:3 and 16:9:
  8,412 globe part-pictures per aspect, no false cuts or unblended parts, and an older-matrix error below 0.1 units.
  The focused test also covers LOD on, including the globe's approach patches.
- **A dark slab over the Death Star surface (around TIME 126) and a missing trench wall (TIME 156, "Pull up!")** →
  both came from the surface fix above. Near the camera, the game swaps a cell for a finer model (5 polygons → 77–1,269).
  That cell was paired with a copy of its model one cell along and blended across the screen → a cell whose older copy
  followed the camera in the previous pair, but is now off its move, is moved with the camera instead. In the trench,
  the 1/depth² refit used z as depth, but there z crosses 0 beside the camera. A few slots took over the fit, and no
  slot stayed on it. The trench walls repeat a few models, so a move of one cell along fitted a third of them. Each
  wall was then blended across a cell or more → the refit is kept only if it holds as many slots as the first fit.
  The surface pairing applies only when most slots are on the fit. Otherwise every slot blends from its own pair, as
  before.
- **TIE fighters and proton torpedoes leaving a trail of copies over the Death Star surface (TIME 152–134)** → the
  surface pairing moved ships with the camera too, so they were drawn from where the camera's move would put them, not
  where they had been. A close TIE started each list too big and shrank → a ship now pairs with the nearest older copy
  of its model, up to its depth away (more if it was already moving). Four other causes were also fixed:
  - Its own older copy counted as taken.
  - A model flying with the camera counted as scenery for every TIE.
  - The X-wing's parts alternate between two models each list, so they never paired and wobbled. They now keep their
    own older slot.
  - A TIE's wings switch to a finer model as it nears, with no older copy. They now take the shift of the nearest
    paired ship part within 400 units. Taking its whole matrix blew up the torpedo plume. Without the 400-unit limit,
    surface cells were dragged and the surface tore.
  The 60% jump guard snapped the overtaking TIE (it stood still for a list, then leapt). It is now 80% for ship slots
  only. At 80% for every slot, a dark slab came back over the surface. A regression test (`--swa-ships`) checks that
  the passing TIE grows in every picture. Laser bolts and objects drawn for a single list stay unsmoothed: that is the
  arcade's own.
- **Dark slabs on the Death Star surface for one picture at 60/120 fps (TIME 151)** → two causes, both in the first
  picture of a list pair (a quarter of the way through):
  - The camera fit failed. The surface cells lie almost in one plane, so the fit is easily pulled off. About ten cells
    were still paired with another copy of their model, a cell or two along, and they pulled the first fit away from
    the rest. With no cell on the fit, every cell was drawn at the newer list's place while its neighbours were
    blended, and the gaps showed a dark polygon that sits under the surface. The fit now starts from the cells that
    the previous pair's camera move predicts within 3%.
  - A cell was paired as a ship with another copy of its model a cell along, about 30% of its depth away. A copy that
    the camera's move carried the previous pair can no longer pair as a ship when it is now more than 20% of its depth
    off that move: scenery doesn't set off.
  The GPU renderer was not the cause; the CPU renderer drew the same pictures. A regression test (in `--swa-ships`)
  checks that slab region at 60 fps timing.
- **The trench's rim changed for one picture (TIME 150)** → cells of the rim were paired as ships with another copy
  of their model 64–100% of their depth away. Past the ships' far guard (80% of depth), such a pair is jumped: the cell
  was drawn unblended, at the newer list's place, for a picture. The ship searches, including the X-wing's own-slot
  fallback, now stop at that far guard, so these cells move with the camera instead. A regression test (in
  `--swa-ships`) checks that no slot is jumped through those pairs.
- **The Death Star's surface changing shape for a picture, all through its runs (attract and cockpit)** → the
  fixes above each guessed, pair by pair, whether a cell was scenery or a ship. A scan of every pair of the attract's
  three surface runs still found dozens of cells blended from another copy of their model. Each was one grid step
  away (2048, 4096 or 8192 units): a cell coming into the list was paired with one leaving it. The general fix is to
  say what the surface is. SWA's video traits name its models' ROM range (`still_models`, 0x1020000–0x1050000; no
  ship's model is in it), and those never move by themselves:
  - a cell with no copy that the camera's move carries onto it is moved with the camera, never paired as a ship;
  - when most of the surface comes off the camera's fit, it is fitted again on the surface alone. This happened in the
    cockpit run (TIME 124), where the cockpit's frame and the ships are half the list, as the camera crossed into the
    next cell. The fit that carries more of the surface is kept, and a fit that carries most of the surface is not
    dropped. Before, 55 pairs lost the camera's move, and 30–75 cells were drawn unblended in each.
  - The surface lies nearly in a plane, so its covariance is nearly singular. The polar iteration went off on it,
    carrying none of the cells. The surface-only fit uses Horn's quaternion method, which always gives the best
    rotation.

  Now no surface cell leaves the camera's move in any of the three runs, apart from TIME 156's "Pull up!", where the
  game's own camera snaps. A regression test (`--swa-ships`) checks the cockpit run.
- **The trench going black for a picture, and its walls changing shape** → two causes:
  - The trench's walls are other models, at 0x20000–0x40000, seen only in the trench, and they weren't in
    `still_models`. Unnamed, they were still paired as ships, and the fit was dropped in most of the trench's pairs
    (25 of 66 slots on it). The traits now name both ranges.
  - The walls' places lie nearly in a plane, which fits its mirror image as well as the real turn. The polar
    iteration sometimes came out at the mirror (a "turn" of 90 degrees, determinant −1). Blended by it, every wall
    was turned inside out and culled, leaving 60–90% of the screen black. That happened several times a trench run,
    TIME 156's "Pull up!" included, which had been taken for the game's own snap. A mirror now falls back to Horn's
    method, which is always a proper turn.

  The trench now matches the arcade's pictures. A regression test (`--swa-ships`) checks TIME 159: the most black in
  a picture is 18% (the arcade's own dark walls), against 68% before.
- **Star cruisers stepping at the start of the asteroid run** → the Full fleet and asteroids are copies hung on the
  stars' matrix, whose own place is no place on screen. Two things dropped their blending:
  - The camera's move fitted a new pairing for the stars' slot (as if it were scenery), with no copies to pair them
    with.
  - Its place crossed the camera's plane (depth near 0), so its move between lists counted as a "fast" part and the
    slot was jumped.

  The cruisers stood still every other picture, in 20 of the 31 pictures around TIME 158. A slot carrying keyed copies
  is now paired with the older list's carrier of its model, and only a turn can jump it; each copy still has its own
  60%-of-its-distance limit. A regression test (`--swa-ships`) checks that every picture blends the copies. A
  remaining hitch near TIME 176 is the game's own: one cruiser jumps back in the arcade's lists too.
- **Glitches along the top edge in the same run** → two separate causes:
  - A copy's key is its source and polygon, and the attract's destroyer manager sometimes reorders the sources
    between lists. A star cruiser's copy was then paired with another cruiser 44,000 units away, still inside the 60%
    limit, so it swept across the top of the screen (TIME 178). A copy is now paired with an older copy of the same
    model when that copy is over four times nearer than the key's pair.
  - Near TIME 172 the camera flies through a big asteroid: some faces sit behind the eye in one list and in front of
    it in the next. Blended, those faces passed just by the eye, and with no near-plane clip, a brown face covered
    the top half of the screen for a picture. Between lists, a face of a moving part (not the still scenery) whose
    corners cross the eye's plane is now left out. The lists' own pictures are drawn as before.

  A regression test (`--swa-ships`) checks both: no copy keeps a pair past a far nearer copy (375 did before), and
  the top third of the picture between the asteroid's lists has 6,900 asteroid pixels (70,000 before, the lists
  themselves up to 38,000).
- **Ships and scenery at the wide screen's edges standing still, then leaping (Death Star demo)** → how far a part
  may move between two lists before it counts as a jump was measured against its z, not its distance from the eye. A
  part beside the camera, seen only at the edges of a 16:9 screen, has a small z: an X-wing passing 300 units to the
  left at z 66–200, moving 5% of its distance each list, moved over 60% of its z. It was taken for a jump, held for a
  list and then leapt. That accounted for 780 of the 1,120 jumps from TIME 180 to the trench. SWA's jump test and its
  ship pairing now measure against the distance, so only 158 jumps remain (shots and fast passes). A regression test
  (`--swa-ships`) checks that the X-wing at TIME 175 is blended in every picture (16 of 38 were not). Some geometry
  still comes and goes at the edges without smoothing too: the game culls for its own 4:3 view.
- **Far surface cells popping in and out in widescreen (Death Star demo, draw distance Full)** → not LOD. Comparing
  the cells drawn at 4:3, 16:9 and 21:9 showed the same models at the same places, but 16:9 left out far cells that 4:3
  draws, even mid-screen. There were two causes. First, the wide side cells are attached as the game draws each band
  of its own list, and the game often draws no cell in the far layer's last bands, so those side cells were dropped.
  Second, the Full-distance ring started past the farthest of the merged headings' lists, so cells nearer than that
  which no list had were drawn by none. As the heading turned, these holes came and went. Now the far layer's side
  cells all come with its first cell, and the ring also fills, from the shortest list's reach out, every cell nothing
  else draws. From TIME 175 to 129, the 4:3 cells missing at 16:9 went from 8,099 to 0. Cells a 21:9 picture shows
  inside the 16:9 frame that 16:9 lacked went from 16,160 to 272, a few far cells at a time at the ring's edge. A
  regression test (`--swa-ships`) compares 4:3 and 16:9 over three stretches (191 cells missing before).
- **Big black wedges flashing for one picture at the screen's edges (Death Star demo, smooth motion)** → not LOD or
  culling. The surface blocks step from one top to another with no face between, both inside a block and from one
  block to the next. The game's own camera only ever sees such a step side-on or off the screen. A blended picture's
  eye, a little to one side, looked into the step and saw the black backdrop through it. A model's open edges (its
  tops' edges that no other face shares and no wall stands on) are now worked out once from its polygon data. In
  blended pictures, two such edges on one line at different heights are closed by a face in the lower top's colour,
  drawn behind everything so it only covers backdrop. Over TIME 150 to 133, every changed pixel was black before, at
  16:9 and 4:3. A regression test (`--swa-ships`) counts one-picture black pixels at the left edge (8,901 before, 1
  now). The low flight from TIME 129 puts some 54,000 open edges in a picture, and pairing them all took 25 ms a
  picture (under 30 fps). Only the cells within 16,000 units (eight cells) take part now: past that a step's gap is
  a pixel or two (109 pixels over 200 pictures), and the pairing takes about 2 ms.
- **The far ground going black at the left for four pictures (Death Star demo, TIME 123)** → the asteroid rule
  above. The ground under the picture's left is one face 270,000 units across. It turns with the view, and a corner
  far off to the side crossed the eye's plane between two lists, so the face was taken for one passing through the
  eye and left out. Now a face is left out only when a corner crosses the eye's plane within 16 times its move
  between the lists. The asteroid's corners crossed within 2 to 8 times their move, this one 80 times. A regression
  test (`--swa-ships`) counts black pixels there (27,432 before, 0 now). The asteroid's count is unchanged.
- **The Super Star Destroyer's hull missing at the bottom right (start of its stage, smooth motion)** → the same
  asteroid rule again. The scripted fly-over at the start of the stage skims about 1,000 units over the hull's white
  top, and the hull moves about 880 units per list. The near corners of its 2,000-unit faces cross the eye's plane
  between lists, at 1 to 6 times their move, so they were taken for faces passing the eye. In every blended picture
  the near top was left out, which showed the grey hull below and black beside it. This wasn't widescreen,
  draw distance or culling: 4:3, Arcade, and pictures without smooth motion drew it whole. A face is now left out only
  when it is smaller than its corner's move: the asteroid's faces were 0.4 to 0.6 times their move, the hull's 1 or
  more. The asteroid's and far ground's counts in `--swa-ships` are unchanged (6,880 and 0).
- **Surface blocks coming and going at the screen's sides from TIME 135 (Death Star demo, third-person view)** →
  mostly the game's own behaviour: the arcade video shows the same. It happens at 4:3 and without smooth motion too.
  Adding three more headings' cells or widening the game's view test changed no near surface cell. What was ours was
  the far end. At 4:3, Full continued only the current heading's list, so the horizon's corners on the left and right
  were empty, and the gaps jumped as the orbiting camera stepped the heading. Full now also takes the neighbouring
  heading's cells each side (at any aspect), as 16:9 already did for its width. A regression test (`--swa-ships`)
  checks that the cells 16:9 draws within 4:3's view are drawn at 4:3 (3,148 of 19,432 missing before, 16 now: one
  cell hidden behind nearer blocks).
- **Tunnel walls flickering in the Super Star Destroyer stage (smooth motion)** → three causes, found one after
  another. None of them was in the game's lists, which are the same at 4:3 and 21:9 in the tunnel.
  - **A wall vanishing for a picture after a collision.** When the ship hit a wall, the game stopped the camera, and
    the list became a cut. Smooth motion carries the camera on past a cut, and here it carried the eye through the
    wall. The wall was then seen from behind and culled, leaving a hole for a picture. A probe render now checks
    whether the carried-on eye crosses a face. If it does, the picture shows the older list as it is, as the arcade
    shows it.
  - **Side walls blinking out without any collision.** This was the asteroid rule above. The tunnel's big side walls
    have near corners that pass behind the eye every list as the ship flies on, so the rule left their faces out of
    every picture between lists. At 120 fps a wall showed in one picture in four. A census over the whole game found
    the 272 models at 0x1100004–0x116482E only in the tunnel, and always carried by the camera's move. The traits now
    name that range in `still_models`, which the rule skips. (A first fix named only part of it, 0x1123b6a onwards,
    which missed the largest side wall. The range was later ended at 0x116284D: the tunnel's last model is 0x11627EF,
    and the models just after it are R2-D2 in the attract mode's hangar. He rides with the camera, so treating him as
    still began each pair where world scenery would have been and made him move in jerks.)
  - **Wall pieces at the screen's edges popping in.** Naming the tunnel as still also turned on the surface's step
    closing above, which is meant for the Death Star's blocks. The tunnel's pieces have open gaps where the lists show
    the black beyond. The step closing filled them in pictures between lists only, so a grey face flashed in at the
    left and right edges. A separate trait, `step_models`, now names the models whose steps are closed: the Death Star
    surface and trench, not the tunnel.
  - **The red girders at the tunnel's end glitching (TIME 97–90).** There were two causes. First, the girders, the
    exit shaft and the tunnel's ceiling slabs are models outside the tunnel's range (0x1095754–0x1095895,
    0x10AB336–0x10AC521, 0x10F601A and 0x10F60D5). A census showed them only in the tunnel and its exit, and always on
    the camera's move. Until they were named in `still_models`, the eye-crossing rule dropped the faces of the huge,
    close girder from the pictures between lists. Second, a jump at each list's own picture. A still model starts
    each pair where the camera's move takes the newer list's matrix back to. That move was fitted to the parts'
    *places* only, then fitted again weighted by depth. With 15–25 parts in view, a few far apart steered it half a
    degree off. The girder's far ends then began every pair a few pixels from where the older list had them, and
    snapped back at the list's picture: one face's corner went 550, 552, 554 (list), 552, 554. The move now takes its
    turn from the still models' own *axes* (a still model's axes turn exactly as the camera does), with the shift
    they agree on. It is kept when it carries at least as many still models as the fitted one did, and the
    depth-weighted refit is skipped then.
  - **The final stage's tunnel mouth garbled (TIME 140–136, after the Death Star trench).** Flying out of the
    trench, the view is the tunnel's entrance in black space, every part on the tunnel's axis. Places on one line
    leave the camera's roll about that line free, so the fitted move came out rolled half a turn (or with the line
    flipped) while the camera turned under 2 degrees. Each part was blended from there, and the tunnel spun into a
    black, garbled screen in the pictures between lists. For places on a line the move is now built directly: the
    least turn taking the line's older direction onto its newer one, then the roll about it that the parts' own
    axes make (they turn exactly as the camera does). The game also re-turns the tunnel's symmetric cross-sections a
    quarter turn now and then, every part at once; when the axes' roll is over 10 degrees off the camera's last
    move, that move's roll is taken instead. (A first fix took the least roll, which dropped the camera's real roll:
    whole pairs of parts started about 6 degrees off the older list, and the tunnel stepped round at each list.)
  - **The red scaffold juddered in the Super Star Destroyer's core approach.** Overhead is one huge still part,
    the scaffold. Near the eye are two dozen parts that ride with the camera (the cockpit, its sights) and the
    player's shots, chains of 8 segments flying off from the cannon. Every fourth list lacks the flickering yellow
    beams, which otherwise outnumber them. Then the fit was the shots' or the cockpit's, every part was off it,
    and the pair was a cut: the scaffold carried on past the list, then stood a frame and leapt, every 8 frames.
    Three changes fix it. A part the camera's last move would carry over 30% of its distance from the eye, but
    that moved under a quarter of that, rides with the camera: it's left out of the fit and blends by its own
    places, and it never votes for a cut. The still models' axes (above) now also give the move when the fit kept
    no still model on it, if most of them agree, and any still model's axes may give the turn (the pulsing beams'
    matrices aren't pure turns). When those axes alone give the move, its size is measured by the scaffold's
    distance from the eye, not its depth: its origin crosses the camera's plane 19,500 units overhead.

  The harness's recorded run leaves the tunnel at 21:9, because the wide view culls differently and the flight
  diverges. So the checks fly it at 4:3 and switch to 21:9 at frame 14400, keeping the recorded inputs. Every
  picture of that flight at 120 fps timing was compared at the screen's edges against its neighbours. The
  remaining one-picture changes are effects: explosions, hit flashes and laser bolts. A regression test
  (`--swa-tunnel`, in `test-swa-video`) renders the tunnel at 4:3 and 16:9 and compares each picture with the
  eye-crossing rule off (4,731,490 pixels lost over 693 pictures with the first fix's range, 0 now). It also checks
  that no tunnel model is passed to the step closing (23,142 were with the tunnel among the step models). A third
  check flies on to the girders at 21:9 and asserts that every blended pair starts the girder exactly where the
  older list has it (48 of 161 pairs were off before, by up to 2.4% of its distance; none now). A fourth replays
  the complete game through the final stage's tunnel mouth into the tunnel at 2:1. It counts pictures between
  lists far blacker than the list's own (36 of 987 before, none now) and parts on the camera's move that start a
  pair over 3 degrees or 3% of their depth from the older list's copy (3,870 of 4,326 before, 441 of 4,300 with
  the least-roll fix, 14 of 4,550 now). A fifth replays the recorded run to the Super Star Destroyer's core and
  asserts that no picture of the approach is a cut and that the scaffold is blended in every one (114 of 567
  pictures were cuts before; none now).
- **A crash at exit on Linux** → a widescreen write ran past the end of each line in the tile chip → found with ASan
  and fixed. ASan now runs clean at several scales and shapes.

## Reintegrating upstream after v1.3.2

The upstream production changes through `a48890d` (the v1.4.0 randomizer and subsequent menu, replay and GPU fixes) are
adapted to the multi-game runtime rather than restoring the original VF-only machine. VF's gameplay state owns
the random and secret fighters, deterministic name seeds, ROM patches for moves, strands and voices, ranking
names, and the Kage mask and language options. Its video customization is supplied through game callbacks;
the shared board does not need to identify a VF character or know its record addresses.

The host keeps the common menu interaction, frame pacing, graphics-driver selection, GPU composition and
renderer rechecks. VF's own host supplies its fighter settings and ranking-name sidecar. VR retains its existing
record-based interpolation and sky-scroll handling.

`make test-vf-gameplay` checks the settings, mask unlock, code patch restoration, reset state and ranking-name
round trip without a ROM. The same test binary accepts a local VF regions directory to check the named seed
catalog, seeded fighter reproducibility, randomized gameplay and ROM restoration; `--native` runs that gameplay
through startup-recompiled code. The existing per-game lockstep tools remain the CPU and RAM cross-check.
The solo random-opponent check also found an indirect dispatch destination missing from VF's address map;
that observed edge is included so the check runs without interpreter fallback.

The shared camera-cut extrapolation follows upstream's updated curve. It intentionally changes two sampled
VR smooth-motion pictures around a cut; record-based matching and the unblended 1x pictures are unchanged.
The disabled upstream `VF_POSE_EASE` / `VF_JOINTLOG` diagnostic experiments are not carried over; normal stance
blending remains the game's own.

Reintegration checks passed: VF's 18,000-frame native lockstep and both 22,000-frame VR course scenarios,
the shared and per-game tests, and the randomized VF test on both the interpreter and native code (337
named fighters, with no native fallback). The randomized interpreter run also passed AddressSanitizer.
At 1x, 150 VF and 100 VR sampled frames matched the pre-integration runner byte for byte. Isolated desktop
runs checked Metal rendering, GPU 2D composition and menu/restart behavior without changing the player's saves.
The SDL-GPU edge shaders still need Windows/Linux runtime validation; this Mac exercises their CPU fallback.

### Upstream v1.4.1 runtime fixes

Production changes after `a48890d` through `df9d796` are integrated into the shared host, menu and renderer,
not copied back into a VF-only runtime. The upstream site's changelog is not carried over. Background
autosaves, menu bounds guards and VF's `fe7baf -> fe7bd4` map edge were already present. The reconciled
gamepad handles and their hotplug tests remain in `src/host/gamepads.h`, rather than reverting to
upstream's older pad assignment code.

GPU composition accepts colour rounding up to 8 per channel and at most 64 pixels beyond that tolerance
in its startup picture; larger errors still fall back to the CPU. The shared machine counts incorrect
GPU pictures separately from device errors, and a successful alternate-driver check clears the previous
driver's failure baseline. GPU fallback reasons appear as timed notices without hiding or enabling the
FPS counter. Notices pause while the menu is open.

Auto's saved findings and SDL-GPU crash markers include `M1_VERSION`, `M1_DATE` and `M1_COMMIT`.
A new build retries the GPU; the same build preserves crash recovery until the player asks to retry.
The marker is flushed in place and covers renderer creation, composition checks and the first 3D check.
On Windows a crashed Vulkan startup tries Direct3D 12 before falling back to the CPU, and the host
disables process power throttling where supported. The Linux container packaging passes the commit ID
through alongside the version and date. Sleep recovery resets pacing and queued audio after gaps over
two seconds, while shorter hitches retain the normal timing behavior.

`make test-host-graphics` checks exact composition rounding boundaries, notice expiry, delayed display,
menu pause and FPS coexistence. The existing shared video, sky, pad, VF and VR profile/gameplay tests
pass. Isolated native desktop runs for both games checked GPU composition, build-specific settings
load/save and simulated sleep. An SDL-GPU host built on macOS also checked current/old crash markers,
the fallback notice and the first menu press retaining Auto while scheduling a retry. Windows power
management and actual Vulkan/Direct3D 12 driver switching still need Windows runtime validation.

### Windows borderless fullscreen

The [upstream VF1 workaround](https://github.com/mr-finster/vf1-recomp/commit/0e2c5dd918636ebc34efd038672ed58ee8279095)
is shared by all three games through `src/host/window_fullscreen.h`. On Windows, fullscreen uses a
borderless window one pixel taller than the display, avoiding the driver fullscreen presentation path
that froze with AMD Vulkan. Returning to windowed mode restores the previous size, position and
maximized state. Startup, menu controls and fullscreen shortcuts use the same state, rather than relying
on `SDL_WINDOW_FULLSCREEN`, which is not set for the borderless window. macOS, Linux and Steam Deck
keep their native fullscreen behavior.

The extra row can put the picture's edges between pixels. Screen-filter bounds are rounded to whole
window pixels so the CRT grille does not duplicate a column and produce a vertical seam.

`make test-host-fullscreen` checks mocked Windows window operations, including the extra row,
repeated toggles, maximized-window restoration and failure recovery, without comparing rendered pixels.
All three native hosts build, and macOS runtime checks cover windowed/fullscreen startup and toggling.
The AMD fullscreen fix and its appearance still need validation on Windows hardware.

## Free camera, paths and recording

The free-camera and recording features from upstream commits `e82fe453` and `441f03e` are adapted
for Virtua Racing, Star Wars Arcade, and Wing War, rather than enabled for Virtua Fighter. **F4** or
**View/Back + R3** toggles the camera, which can also be enabled from **Display > Free camera**. The
shared machine applies an extra transform after the game's camera transform; this is an offset from
the game camera, not a world-anchored replacement. In live play, the host disables gameplay
controls while free camera is active.

VR's default local-multiplayer mode uses a separate host loop, even with only one player.
That loop has its own F4 handler, movement controls and Display menu entry, applying the free-camera
state to the active replay viewer or live cabinets. During replay, arrow keys and R control camera
look and reset instead of replay direction and speed. The split-screen regression checks F4 toggling
during replay as well as menu activation.

### Scripted camera paths

In the standard VR/SWA/Wing War host, set `M1_TEST_FREECAM_PATH` to a text file. Lines support `key` camera
poses and `at` events; `#` starts a comment. Times are game frames, and a leading `+` makes a time
relative to the previous line:

```text
at 0 on
key 0 pos 0 0 0 look 170 0
key +120 rel 10 90 2 look -170 10
at +120 off
```

`pos x y z` sets an offset from the game camera, `rel radius azimuth height` expresses that offset
as a radius and azimuth in degrees plus height, and `game` uses the origin. `look yaw pitch` angles
are in degrees; `lookat game` points back toward that origin. Events are `on`, `off`, `pause`,
`unpause`, and `quit`.

### Recording

Set `M1_RECORD` to an output directory to record a run in the standard VR/SWA/Wing War host.
FFmpeg must be available on `PATH`; the directory receives `video.mp4` and stereo `sound.wav`.
`M1_RECORD_FROM` and `M1_RECORD_TO` select an inclusive game-frame range (default: from frame 0
through the end), and `M1_RECORD_HZ` sets the video rate (default: 60, range: 1–240).

Scripted camera paths and recording are initialized only in the standard host. VR's default
local-multiplayer host returns before that initialization, so these environment variables do not
enable paths or recording there; interactive free camera is available in both host loops.

## VR's race-start and race-finish HUD placement

HUD edge pinning also remains active through race-start phase `0x13`, between
countdown/grid `0x12` and racing `0x14`. Omitting that short transition made the
captions, gauges and map briefly return to 4:3 positions while the course stayed
wide. The nonvisual `--hud-transition` ROM regression checks uninterrupted
edge offsets on every frame from countdown into racing on Beginner and
Intermediate, without modifying RAM.
Manual inspection of 16:9 countdown, start and GO frames confirmed stable HUD
anchors. Run the offset regression with
`build/bin/model1_video_test build/vr --hud-transition`; it does not compare
rendered pixels.

Widescreen HUD edge pinning must remain active after racing phase `0x14`.
The speed readout, position gauge, lap times, position pointer and circuit map
otherwise return to their centered 4:3 positions while the 3D scene remains wide.
The shared placement guard now includes race-end phases `0x15` and `0x16`,
GOAL initialization `0x19`, and the sustained GOAL display `0x1a`.
Results setup `0x1b`, results `0x1c`, and name entry `0x1e` retain their separate
layouts; 4:3 rendering is unchanged.

The first fix added only `0x19`, and its ROM test sampled that initialization
phase. That was insufficient: `FE4E16` advances immediately to `0x1a`, whose
handler at `FE4E87` keeps displaying GOAL and the race HUD. The corrected
`--goal` regression checks actual position, speed and lap-time pixels at their
edge anchors across 133 sustained GOAL frames, as well as the existing GOAL
animation interpolation. Synthetic video tests cover tiles, direct polygons,
the pointer and map view offsets across four widescreen aspects and 1x/2x
render scales, with explicit unchanged 4:3 and non-race layout checks.

Validation: `make test-model1-video` and
`build/bin/model1_video_test build/vr --goal`.

## VR's extended draw distance

VR does its distance culling in the V60 program, before submitting objects to the shared renderer. Its routine
at `FF7C1E` selects visible cells from a 5x5 neighborhood of the camera in a 16x16 course grid, each cell 128 units
wide. At `FF7DC5` it finishes the scenery list at `501CC0`; the camera's cell and visibility mask are still in
R21 and R22. The game's separate near-cell lists support collision and streaming and must not be enlarged.

An earlier maximum-distance implementation expanded the CPU's list through an in-memory ROM patch,
set all scenery visibility bits, and raised the global polygon budget. That increased emulated CPU
work and could also change dynamic-object submissions. After an attract-mode car-position discrepancy
was reported, this coupling was removed rather than compensating with simulation timing changes.

VR still observes the completed-list write, but only remembers which cells the arcade selected.
At the first static-scenery matrix write (`FF8500`, called from `FF8469`, return address `FF846F`),
it reads additional static object records from the course table at `501948`. Those objects are attached
to the matrix's display-list offset as host-only metadata, without inserting CPU commands or writing
ROM, RAM, visibility bits or the polygon budget. All 256 cells are considered, nearest first, without
distance or directional culling. A selected cell is not necessarily submitted: `FF84A2` skips it when
the cumulative polygon cost at `5011A0` exceeds the budget at `5011B0`. The host follows that same
per-cell budget check, including each object's cost in the third record word, and supplements skipped
selected cells too. Otherwise nearby buildings disappear when they enter the arcade's selection,
then pop back in when the budget permits them.

With Full distance and LOD enabled, cars and impact models can exhaust the budget before the
first scenery cell (notably on the Beginner countdown). Skipping every cell also removes the matrix
needed for the host-only track, so Full admits the first cell at `FF84A2` while scenery is pending.
The host accounts for that cell as submitted and fills in the rest. Later cells retain their normal
budget checks; Arcade distance, collision masks, and the stored budget are unchanged.

While VR's look-back control is held, the renderer rotates the world 180 degrees, preserving
the HUD. Arcade look-back supplements only the camera's original 5x5 cell neighborhood,
without its forward-facing visibility restriction. The camera cell is captured from R21 at
`FF7DC5`, before later routines reuse that register. Static scenery, extra cars and breakable
boards are restricted to that neighborhood, and so are the renderer's copies of culled animated
props. The rear-view renderer clips geometry outside its view, and collision checks still
use the original stored masks. Full distance continues to supplement the entire course.
External views orbit the player's car origin and upright axis from the world-space matrix
submitted by `FEFB46`, keeping the car's distance and on-screen position rather than turning
away from it. The pivot is recorded with each display list and follows the car's interpolated
matrix in smooth frames. The onboard view turns in place. While looking back onboard,
the renderer replaces the player's cockpit nose model with its normal full body descriptor,
including its texture, without changing the emulated display list or car state. Forward
onboard views, external cameras, separate wheels and damage models remain unchanged.
The panorama column selection is
shifted by half a turn without changing
the camera heading in RAM. Releasing the control restores the selected camera and draw-distance
behavior; free camera remains a separate mode.

The shared renderer draws these objects with that matrix and its material/light state. Interpolated
frames snapshot the extra objects with their matrix slot, so they use the same camera interpolation
as the world. Additional geometry has its own depth-sort accumulator, leaving the original objects'
inherited sort depths unchanged. Static scenery bypasses the arcade budget and command-buffer limit,
but does not change which cars the CPU submits. Renderer geometry allocations have explicit bounds
checks to prevent full-course geometry from overflowing the finite point/quad buffers.

## Bringing up Wing War

Wing War (1994) uses the Model 1 board, but it does not use the same I/O board as Virtua Fighter,
Virtua Racing, or Star Wars Arcade. The supported set is MAME's World `wingwar` parent set, named
`wingwar.zip`; the distinct regional clones and Wing War R360 set are not separate supported sets.
The ROM table is based on MAME's `ROM_START(wingwar)` and includes the game's V60 program, sound
CPU and PCM data, polygon ROMs, interleaved TGP data, and its own TGP program (`315-5711.bin`).
The table preserves MAME's byte/word interleave and reload offsets rather than treating the archive
as flat files. The shared Model 1 CPU-board ROMs are still checked and loaded by the common ROM-set
loader. MAME marks `315-5711.bin` as a bad dump; the supplied file's CRC matches that entry.

MAME configures the game with the Advanced Model 1 I/O board (`model1io2`) and BIOS
`epr-16891.6`, not the legacy board firmware used by `model1io.zip`. Wing War therefore requires
`model1io2.zip`; the ROM loader finds that BIOS by CRC and rejects a missing or damaged copy. The
board runs its own 9.8304 MHz Z80 program and models the 315-5338A's dual-port transfers and input
ports, the serial ADC, its 93C46 EEPROM, and output latches. The main V60 sees the shared dual-port
RAM as it does on the cabinet, rather than receiving input values from a title-specific shortcut.
Its TMPZ84C015 CTC channel 1 supplies the periodic BIOS interrupts needed to initialize that
transfer path. The common legacy I/O board used by VF, VR and SWA remains unchanged.

The analog channels are stick X, stick Y, and throttle. Their neutral values are `0x80`, `0x80`,
and `0x01`; X is reversed, Y is not, and throttle spans `1` through `255`. The host maps the left
stick to flight control and the right trigger to throttle. The four view selectors are split across
the system and player input bytes; the host presses them through a single Change view control
(see "Wing War's Change view button"). Weapon buttons remain on the player byte. These values enter through the Advanced board's input
callbacks and ADC, then the board firmware transfers them to dual-port RAM for the V60.

The shared MAME-derived V60, TGP, video, and sound implementations handle the game, and its profile
enables the existing frame interpolation at 30 Hz. The initial bring-up used the V60 interpreter;
desktop and release builds now use the native backend by default (see "Wing War as a native build").
The cold-boot regression inserts a coin and presses Start, verifies Start
reaches the board's dual-port RAM, and first observes 3D geometry on frame 493; geometry is submitted
in 206 of the 700 simulated frames, with about 4.8 million TGP cycles executed. It also checks the
Advanced board firmware's shared-RAM signature and that the TGP program is active. This proves that
the ROM-backed machine boots into active 3D output, not that every mission, sound effect, EEPROM
setting, or real-hardware I/O behavior has been validated. The Advanced board's diagnostic LCD and
R360 drive connector are not implemented. Desktop linked-cabinet support is experimental, as
described below.

Validation with the local World archive and `model1io2.zip`: `make test-wingwar-profile`,
`make test-wingwar-romset`, and `make test-wingwar-boot`. The ROM-set check verifies the Advanced
BIOS in addition to the game ROMs, and compares its extracted image with the C++ loader. The boot
test checks the board clock advances, digital inputs transfer through DPRAM, and the game reaches
active 3D output after coin and Start.

### Wing War's linked-cabinet investigation

The World ROM's settings record contains a communication enable byte at offset `0x24` and a
board mode byte at `0x25`. On boot these appear at `0x40f824` and `0x40f825`. In the tested
two-cabinet setup, enable is `1`, and the first and second cabinets use modes `1` and `2`.
The test edits both the checksum-protected record and its backup in each I/O board EEPROM; this
is now handled by the checksum-aware settings helper for the local host.

The ROM's setup routine at `0xb2e` checks communication-board RAM, clears it, writes the mode to
`0xb00001`, toggles CN at `0xb01000`, and waits for board status. Once connected it reads the
cabinet ID and count from `0xb00002` and `0xb00003`, retaining the zero-based ID and count at
`0x40ef00` and `0x40ef01`. The loop at `0xac7` publishes a `0x1c4`-byte local record from
`0x40e388` at `0xb00010` and sets `0xb00004`; the loop at `0xa94` reads two records from
`0xb001d4` into `0x40e000` and `0x40e1c4`. The existing M1COMM HLE supplies IDs and delivers
these slots; this describes the emulated exchange, not a validation of the physical serial protocol.

Wing War's `local_link` session wraps the scanline-lockstep `linked_pair`; it requires two distinct
machines and does not offer a monitor. The Wing War host opts in to experimental desktop local
multiplayer. `make test-wingwar-link` uses the World ROM, Advanced I/O
firmware and interpreter. Both cabinets report two participants, and each ROM reads both
distinct cabinet records. With free play, a Start press on cabinet 1 moves its phase at `0x40f006`
from `2` to `0x0c`; cabinet 2 receives that phase in the first record and enters phase `9`.
When cabinet 2 presses Start 200 frames later, both advance to phase `0x0c`, subphase `0x0f`
in the tested run. During the subsequent gameplay phase the test applies different flight inputs,
checks that both boards exchange once per frame, and verifies changing peer position words pass
through both board snapshots, each ROM's received records, and its scene data. It requires the
received value to match a board snapshot from the last 12 video frames. The scripted run then
observes both machines reach subphase `0x18` and return to demonstration phase `2`. After another
linked start it resets both machines during subphase `0x0f`, starts again, disconnects the transport
during play, restores standalone roles and verifies both machines boot and accept Start.

The same test runs two native cabinets against two interpreter cabinets with the shipped map.
It compares CPU registers, work RAM, NVRAM, EEPROM, I/O and TGP cycle counts, and link-board
snapshots at every frame, and requires zero native function fallbacks throughout each boot and
play segment. The linked paths revealed missing native entries, now retained in
`src/games/wingwar/native_entries.txt` and the shipped map. These phase values are observations,
not a complete description of gameplay or a verified match result. The test does not establish
that players can see or damage each other, cover other match outcomes, or validate the visual
layout. The standalone attract cycle spans phases `2` through `7`; the service menu retains
the current phase while setting the busy byte at `0x40f004`.

The host sets standalone or linked roles before boot using the checksum-protected settings record,
waits for the ROM's busy-to-ready transition, and permits a queued join in phase `2` (the
demonstration) or phase `0x0c`/subphase `3` (game selection). Joining reboots both cabinets into
linked selection and uses Player 1's game assignments; a request during gameplay waits for the
demonstration. Reset
and Player 2 controller removal restore standalone operation. `make test-wingwar-local-host-desktop`
checks joining, queued-join cancellation, reset, controller removal, and a solo launch after linked
settings have been saved, using nonvisual desktop events. It also checks both cabinets are in
subphase `0x0f` before testing F3 reset and controller removal during linked play. The linked-play
validation above remains limited; the test does not verify the visual layout or a match result.

### Wing War's initial scripted code coverage

`src/games/wingwar/script.cpp` registers two interpreter coverage scenarios: `boot` runs
700 video frames from reset, and `attract` runs 7,200 (two minutes at the board's 60 Hz
video timing, not 7,200 interpolated pictures). The empty/default scenario aliases attract.
Both keep every digital button released, both stick axes centered at `0x80`, and throttle
at `0x01`. They do not insert coins, press Start, or apply the desktop's PC-mode settings.
The runs therefore exercise the ROM's cold boot and unattended demonstration, not gameplay.

```sh
make wingwar-coverage
make test-wingwar-script
```

The shared `model1cov` tool writes `build/cov/wingwar/coverage-boot.txt` and
`build/cov/wingwar/coverage-attract.txt`, containing `pc` execution counts, `edge` flow
transitions, and `irq` handler targets. Frame lengths can be overridden with
`wingwar_COV_FRAMES_boot` and `wingwar_COV_FRAMES_attract`. Coverage collection uses
unchecked scripts, as for other games; the separate ROM-backed script regression checks
the I/O signature, active Advanced-board and TGP clocks, at least 100 geometry-submitting
frames by frame 700, and at least 100 more after boot during the attract run. These checks
inspect geometry submission counts, never rendered pixels. It also verifies scenario
selection, neutral inputs, seed-independent inputs, and premature-run failure.

The initial World-set boot trace recorded 3,103 instruction addresses, 3,367 flow edges,
and one interrupt target. The attract trace expanded this to 15,586 addresses and 17,606
edges, also with one interrupt target. Importantly, 53 boot addresses and 232 attract
addresses execute inside work RAM (`0x400000..0x410000`). The present ROM-only analyser
cannot turn these into native functions merely by adding address hints. The overlay
investigation below identifies their origin and observed lifetime; native support remains
to be implemented. Gameplay, service, and other input-driven scenarios remain untraced;
these initial files are build-local evidence, not a shipped address map.

### Wing War's RAM-code overlays

Byte-level write tracing over the same 7,200-frame World-set attract run shows that all
232 executed work-RAM instruction addresses lie in `0x40D000..0x40E000`. The observed
code is copied verbatim from ROM, not synthesized instruction by instruction. There
are eight destination slots, with these ROM sources (exclusive end addresses):

| RAM slot | Base table `003668` | Alternate table `0036CC` | Alternate table `003730` |
| --- | --- | --- | --- |
| `40D000` | `00258E..0025A3` | same as base | `0025A3..00261F` |
| `40D200` | `002701..0027A8` | same as base | `0027A8..0028B6` |
| `40D400` | `002A1A..002AD5` | same as base | `002AD5..002BF7` |
| `40D600` | `002DE4..002EAF` | same as base | `002EAF..002FE1` |
| `40D800` | `002BF7..002CBA` | same as base | `002CBA..002DE4` |
| `40DA00` | `002FE1..00311B` | same as base | `00311B..003255` |
| `40DC00` | `003255..003324` | `003324..0033E4` | `003456..003516` |
| `40DE00` | `003E2C..003E70` | same as base | `003E70..003F00` |

The routine at `002538`, called from `001D20`, walks the fixed table at `003668`.
Each row contains destination, ROM start, and ROM end words. The byte-copy instruction
at `002555` moves `[R2+]` to `[R1+]`; R3 is the source length. A negative destination
terminates the table. The routine at `002560`, called from `039B1E`, uses the byte at
`7302[R25]` as a word-scaled index into the pointer table at `00365C`: selector 0 or 2
selects `003730`, and selector 1 selects `0036CC`. Its copy instruction is `002583`.
Both loaders first clear the word at `7290[R25]`. The copied routines include
TGP commands and model transforms, rather than just data tables.

Observed lifecycle, using the machine's zero-based frame counter:

- Frame 0: startup instructions `0000A0`, `0000A3`, `0000A6`, and `0000A9`
  zero the watched region as part of the V60's RAM initialization.
- Frames 477, 1891, 2503, 3721, 4939, and 6177: all eight base routines are copied.
- Frames 2504 and 4940: table `0036CC` replaces the base set, changing the `40DC00` routine.
- Frame 3722: table `003730` replaces all eight routines with its alternate set.
- No other writes to the watched region occurred in this run. Reloads use the table's
  exact byte lengths, without clearing unused slot tails; a shorter overlay leaves the
  previous tail intact.

`make test-wingwar-ram-code` reproduces the trace without a shared-machine hook change:
a test machine overrides the existing virtual byte/halfword bus writes. It verifies
every copied byte against the ROM source register captured before the instruction,
checks each completed copy against its selected ROM table, and checks every RAM opcode
fetch against its latest byte provenance. It observes 72 copies, 17 distinct
destination/source/length mappings, and 538 changed writes at previously executed
opcode addresses. Unexpected writers fail explicitly. No rendered pixels are inspected.
This identifies the lifecycle for boot/attract only; gameplay could introduce additional
selectors, tables, or writers.

For native recompilation, one address-only RAM map or one boot snapshot is insufficient:
the same runtime PC can contain different instructions later. The experimental native backend
uses overlay-aware analysis and native dispatch guards that follow the currently
loaded bytes, including retained tails. Decode copied bytes at their RAM execution
addresses so PC-relative control flow and the existing PC-sensitive host hooks remain
correct. ROM source addresses alone must not replace the game's runtime PCs.

### Wing War's experimental native overlay execution

Wing War's profile declares `40D000..40E000` as mutable executable memory. The coverage
tool includes a `ram 40d000 40e000` hint, and the analyser preserves it when writing the
provisional map. Fixed ROM discovery is unchanged. Explicit-range analysis is used
separately when a call first reaches RAM: the native backend snapshots the currently
loaded bytes and discovers that entry's control flow at its actual RAM addresses.
It does not translate runtime PCs to the ROM source.

The selected recompilation context owns a RAM resolver alongside its fixed ROM table.
RAM entry calls select a cached native function only when its entry and whole range
snapshot match, otherwise compiling the current version. This includes unused tails
left by shorter copies. RAM functions guard each instruction's bytes before execution;
if an interrupt, slice suspension, nested call, or memory write has changed the next
instruction, they leave the stale function and resolve the current PC again. All cached
functions retain their executable storage until the owning program is released, since
an older function may still be suspended on the coroutine stack. Separate contexts
keep independent snapshots and native functions. Invalid or overlapping RAM ranges fail
explicitly; unexpected runtime decoding/compilation failures report the PC and abort.
Instructions not supported directly by SLJIT still use the existing single-instruction
handlers, as in VR/SWA; this is not a claim of eliminating those handlers.

```sh
make test-wingwar-native-overlays
make test-wingwar-native-shared
```

The first target generates `build/gen/wingwar_map.txt` from the boot/attract traces plus
`src/games/wingwar/native_entries.txt`. That address-only supplement contains 20 reset,
computed-jump, and ROM-overlay-exit continuation entries found by nonvisual lockstep;
it makes the provisional map reproducible without private accumulated fallback logs.
The existing runtime-entry logging remains available for future coverage expansion.
The map currently finds 881 ROM functions and is not shipped as the complete game map.

The regression runs the real World ROM for 7,200 frames with neutral inputs and compares
all 68 CPU registers and the materialized PSW on 3,052,800 scanline boundaries. At frame
boundaries it compares battery/work RAM, original display-list bytes, TGP and Advanced
I/O clock totals, geometry counts, and the recovered cameras used by the Wing War hooks.
The initial strict run compiled 16 RAM entry/version combinations, reused cached
versions 28,382 times, and had zero missing-function interpreter fallbacks. Synthetic
checks change the next instruction while its old native routine is suspended, restore
a cached version, reset the coroutine stack, and interleave two contexts containing
different bytes at the same PC. Shared VR and SWA checks each run 3,600 neutral-input
frames against their shipped native maps, with identical nonvisual state and no
missing-function fallbacks. None of these tests compare pixels.

For investigation only, the test binary accepts `--collect-fallbacks` after its regions
and map arguments: it still checks state equivalence but allows/logs missing-function
entries instead of stopping at the first. The default make target remains strict.
Wing War's desktop build and release packages now use this native backend by default
(see "Wing War as a native build" below).

### Wing War human gameplay recordings

Gameplay coverage uses human sessions rather than synthetic flying inputs. The shared
desktop input recorder/replayer now accepts Wing War as well as SWA. It keeps the
existing verified-prefix handoff: the recording includes the cold-boot prefix and then
every live cabinet-input frame. It is an input log, not a video or a machine-state save.

```sh
make wingwar wingwar-recording-seed
build/bin/wingwar build/wingwar --interp \
  --replay-inputs build/wingwar/boot.inputs --record-inputs build/wingwar/session.inputs
```

The seed is generated by the ROM-backed script test: 700 neutral-input frames and their
final RAM hash, from a new player's saves (difficulty 1; see Game Assignments), stored
in the seed as its starting EEPROM. The desktop replays this prefix, verifies the hash, and pauses for
manual control. Press P to play, insert a coin (5), and press Start (1). Play and choose
aircraft normally, use weapons and views, and include deaths/continues if possible.
Pause with P to save a checkpoint, or quit to save the whole session. Each session
needs a new output filename; existing recordings are not overwritten at launch.
F3/reset saves and ends the current recording; after that reset the session plays
normally (a Play style change to PC, for one, then skips the boot screen and sets free
play), still without touching the player's saves. The replay/recording session does not
load or save cabinet NVRAM, EEPROM, or user settings. It starts in Arcade 4:3 at 1x,
30 FPS, with Wing War LOD Off so saved LOD settings cannot change the replay's simulation.
Do not change LOD or cabinet settings mid-recording: they are not recorded per frame.
The window title identifies Wing War at handoff and pause rather than incorrectly naming SWA.

Wing War also offers **Esc > Cheats > Invincibility**, off by default and cleared on
restart, without saving it to user settings or the cabinet EEPROM. It blocks damage
and hit-induced spinning by consuming the local aircraft's collision event at
`01f142` and returning zero before the ROM adds hit impulses, steering penalties,
hit counters or spin flags. The latch is explicitly acknowledged, since returning
zero skips the ROM's nonzero-event acknowledgement. Its halfword index at
aircraft offset `4c` is scaled by two into the event table at `502b00`.
The aircraft must match the local-pilot pointer at `40f32c`, not merely one of the
combat records `40b400` and `40b800`: the other record is the CPU opponent, not a
second human player. Protecting both had made opponents invincible too.
It does not refill health, stop the timer, change flight controls, or protect CPU
aircraft. Interpreter and native tests execute the actual ROM damage path, including
lethal hits, with the toggle on and off and either combat slot selected as local.
They also execute the ROM's live stick/throttle copy after damage with both settings.

Enabling protection during a hit reaction also restores that reaction family's
normal handler, clears its recovery flag (bit D), visual angle/position corrections
and counter, and releases its steering penalty (`9a`/`9b`). This recognizes only
the ROM's hit-reaction handlers, rather than bypassing every response dispatch.
Ordinary flight integration, world-boundary collision physics and UFO AI are not
replaced. Existing physical momentum is not erased when enabling the cheat.
Tests inject repeated UFO event types with and without protection, in both local
slots and both execution modes; they verify that hit reactions end, steering
commands are no longer attenuated, health is preserved, and disabling protection
restores event delivery. CPU opponents and the missile-only toggle remain unchanged.

Earlier implementations spoofed global immunity or bypassed response dispatch.
A subsequent health-only version preserved motion exactly across nonfatal hits,
but also preserved the repeated spins the player wanted to avoid. In the reported
UFO recording that version spent 1,952 of 3,923 protected flight updates in the
full-spin handler. The event-consumption implementation intentionally removes
those hit reactions instead of claiming that unchanged motion is the desired
result. Simulation-state checks are not a substitute for manual flight-feel and
appearance checks.

The corrected 36,647-frame human UFO replay consumes 349 incoming protected hits.
An active spin at the toggle clears on its first protected update; the subsequent
3,922 flight updates use the normal response handler, and health stays at 32.
Strict interpreter/native replay matches all 15,538,328 scanline states and the
final RAM checksum with zero fallbacks after adding nine newly reached UFO entry
hints. This verifies replay determinism and hit-state recovery, not visual feel.

That event gate missed a separate projectile knockback routine: at `01fb9c` and
`01fba1` it adds R15/R17 directly to the target aircraft's pitch/roll impulses
(`b8`/`bc`), without going through aircraft damage. Here R24 is the projectile;
the target is R0. Tracing the subsequent right-drift report with neutral input
showed repeated positive roll impulses from this path. Invincibility now cancels
only those additions, retaining the existing impulse and the ROM's other physics.
The guards require the exact instruction, operand address and local target pointer;
CPU hits, unprotected hits and the infinite-missiles-only toggle are unchanged.

Interpreter/native ROM tests cover repeated positive and negative projectile
impulses, both local slots, both game-mode division paths and all cheat masks.
They also execute the actual steering, bank integration, collision-impulse and
damping routines under repeated fire across all five aircraft: neutral bank stays
below 256 angle units, and both stick directions produce the corresponding bank.
In a 1,000-frame neutral-input UFO check, the large repeated banks disappear;
left/right control trials reach opposite banks. Normal heading/boundary corrections
still apply, so this is not a claim that the aircraft holds a fixed world heading.
The latest 36,137-frame human replay checks that all 206 protected projectile
updates preserve existing impulses. Strict interpreter/native replay matches all
15,322,088 scanline states and its final RAM checksum with zero fallbacks; ten new
entries and forty continuation entries from the rebuilt map are retained as hints.
Manual flight-feel validation is still required.

**Esc > Cheats > Infinite missiles** is independent of invincibility, also off by
default and cleared on reset. At the local aircraft's magazine test (`01fd6f`), it
restores the original stock from the same per-aircraft ROM table used by weapon
initialization (`1feb18`, byte 2 of its selected entry). Empty magazines refill too.
Launch costs, single/dual missile behavior, cooldowns and reload timing stay intact,
and CPU stock is unaffected. Turning it off leaves the remaining magazine available.

The earlier 31,903-frame UFO input replay exercised flags `0 -> 1 -> 3 -> 2 -> 0`,
including missile firing, and supplied additional UFO native entry hints. That
test proved replay equivalence, not correct flight behavior; the hit-recovery and
steering-penalty checks above exercise the requested change explicitly.

Recordings that use cheats are written as `M1INPUT 3`: the header retains version 2's
starting EEPROM (or `-` for a blank EEPROM), and each input frame adds a decimal
32-bit cheat mask after the eight analog values. Wing War bit 0 is invincibility;
bit 1 is infinite missiles. Both toggles and their combinations are recorded.
Capture, replay, coverage and native-equivalence checks apply the mask before each
frame, including transitions back to zero and replay-prefix handoff. Unsupported
bits are rejected. Recordings without cheats retain the existing version 1/2 format;
old recordings replay with cheats disabled.

The initial 35,000-frame cheat replay supplied four more native entry hints
(`023008`, `02301b`, `017e0a`, `017e1f`). Recordings made with the earlier,
both-aircraft invincibility can have different final checksums after the local-only
correction or subsequent hit-reaction changes; start new sessions from
an uncheated prefix.

In the local `complete-20261109d.inputs` recording, frame 28,500 is live UFO combat
with player health remaining. Frame 30,354 is already after the player's destruction,
with zero health: enabling invincibility there cannot revive the aircraft or return
control during the death/continue sequence. Use `--replay-until 28500` for the live
handoff and enable the cheat before resuming.

The corrected local-only cheat was checked using that recording through frame 33,449,
enabled for frames 28,501--33,000. The ROM copied live pilot axes on 2,250 updates
while protection was enabled, never deducted local-player health, and still applied
damage to the CPU opponent. The resulting input log is also checked against native
CPU state on all 14,182,376 scanlines and the final RAM checksum, with zero native
fallbacks; newly reached UFO paths are retained in the native entry hints.

To collect coverage from the full human recording:

```sh
frames=$(awk 'NR == 1 { print $4; exit }' build/wingwar/session.inputs)
build/bin/model1cov --game wingwar --replay-inputs build/wingwar/session.inputs \
  build/wingwar "$frames" build/cov/wingwar/coverage-human-session.txt
make build/gen/wingwar_listing.txt
build/bin/wingwar_native_overlay_test build/wingwar build/gen/wingwar_map.txt \
  --replay-inputs build/wingwar/session.inputs
```

Coverage replay requires the full recorded frame count and verifies the final RAM hash
before writing coverage. It rejects a scenario/replay combination, wrong game, malformed
recording, unavailable axes, and final-state divergence. Wing War's map build includes
existing `build/cov/wingwar/coverage-human-*.txt` files. Replay the same recording through
the native equivalence test to compare registers, RAM, display lists and timing with
the interpreter and verify its final recorded RAM hash; it fails on missing-function
fallbacks by default. For investigation, append `--collect-fallbacks`, regenerate the map,
and rerun strictly. Each additional human session still needs its own verification;
no visual correctness is claimed from recorded-input or neutral-prefix validation.

The first paused human session supplied 24,149 frames (about 6 minutes 42 seconds).
Its interpreter replay matched the recorded final RAM hash and reached 21,616 unique
instruction addresses, including 299 RAM addresses, with 24,892 flow edges. Merging
this with boot/attract coverage increased the observed-address union to 26,116.
Native replay identified five additional continuation entries (`007597`, `016564`,
`007B55`, `01814C`, and `017793`), now preserved in `native_entries.txt` rather than
depending only on accumulated runtime logs. With these entries the provisional map
finds 1,514 ROM functions. The full replay compares 10,239,176 scanline CPU states;
RAM, display-list bytes, geometry counts, and TGP/I/O timing match, with zero
missing-function fallbacks. This validates the supplied session, not every aircraft,
mission, ending, or service-mode path. Recordings and coverage remain build-local.

The same human recording was then extended through the player's reported game over
to 32,669 frames (about 9 minutes 4 seconds). Its final recorded RAM hash also verified.
Coverage reached 22,032 unique PCs (299 in RAM) and 25,486 flow edges; the merged
boot/attract/human union reached 26,518 PCs. Seven more continuation entries were
preserved: `00C084`, `00453E`, `0180B4`, `00C14D`, `00C2BD`, `00BDBE`, and `00C35B`.
The updated provisional map finds 1,554 ROM functions. Strict replay of all 32,669
frames compared 13,851,656 scanline CPU states with identical RAM, display lists,
geometry counts, TGP/I/O timing, and final recorded RAM hash, with zero function
fallbacks. Game over is reported by the human player, not inferred from pixels or
an independently mapped game-state flag.

The recording later extended through the player's reported draw to 42,991 frames
(about 11 minutes 57 seconds). Its recorded RAM hash verified, and coverage reached
24,385 unique PCs, including 397 RAM PCs, with 28,280 flow edges. The merged coverage
union reached 27,013 PCs and the provisional map found 1,567 ROM functions. No new
continuation hints were needed. Strict native replay compared 18,228,184 scanline CPU
states, compiled 19 RAM entry/version combinations, and completed with identical
RAM, display lists, geometry counts, TGP/I/O timing, and final recorded RAM hash,
with zero function fallbacks. The draw outcome is human-reported, not pixel-checked
or independently verified from a mapped result flag.

An additional human-reported flight with another plane, ending in a loss, extended
the recording to 52,189 frames (about 14 minutes 30 seconds). The final RAM hash
verified. Coverage reached 24,499 unique PCs (398 in RAM) and 28,449 flow edges,
with 27,056 PCs in the merged coverage union and 1,570 ROM functions in the
provisional map. Strict replay compared 22,128,136 scanline CPU states and compiled
20 RAM entry/version combinations, with identical nonvisual state and zero function
fallbacks. No new continuation hints were required. The aircraft identity and loss
are human-reported rather than inferred from pixels or mapped result flags.

A second complete-run recording (`complete-20261109d`, from a new player's saves at
difficulty 1) reached the UFO stage at 30,354 frames. Its strict native replay fell back
to the interpreter at frame 2,238 (`01003D`): 77 entry points this run's aircraft,
stages and UFO approach use had never been reached by the earlier session, 13,930
fallback calls in all. Each was found with `REC_RUNTIME_ENTRIES` and `--collect-fallbacks`.
After adding them and this recording's coverage, two more (`018EC7`, `018F70`) were
found. Those calls had been hidden inside interpreted fallbacks. All 79 are kept in
`native_entries.txt`, and the provisional map now finds 1,750 ROM functions. The regenerated map
was promoted to `assets/games/wingwar/wingwar_map.txt`. Strict replay of all 30,354 frames compared 12,870,096
scanline CPU states with identical RAM, display lists, geometry counts, TGP/I/O timing
and final recorded RAM hash, and zero function fallbacks. The stage reached is
human-reported.

A later human playthrough (`playthrough-20261110-082800`, 19,142 frames) exposed 11
more native continuation entries and 8,571 interpreter fallback calls. Adding those
entries exposed three further entries hidden inside the interpreted calls. All 14
are kept in `native_entries.txt`; the regenerated map contains 1,764 ROM functions
and is promoted to `assets/games/wingwar/wingwar_map.txt`. Strict replay with that
map compared 8,116,208 scanline CPU states with identical RAM, display lists,
TGP/I/O timing and final recorded RAM hash, and zero function fallbacks.

The next checked playthrough (`playthrough-20261110-091145`, 7,303 frames) exposed
22 missing entries and 12,142 fallback calls. Adding those exposed four further
entries (74 calls). All 26 continuation hints are retained in `native_entries.txt`.
The promoted native map now contains 1,792 ROM functions. Strict replay compared
3,096,472 scanline states with identical RAM, display lists, TGP/I/O timing and
final recorded RAM hash, and zero function fallbacks.

Extending that recording to 13,074 frames exposed six more continuation entries
and 60 fallback calls. After retaining those hints, the promoted map contains
1,799 ROM functions. Strict replay of the extended recording compared 5,543,376
scanline states with identical RAM, display lists, TGP/I/O timing and final
recorded RAM hash, and zero function fallbacks.

Extending the same playthrough to 19,817 frames exposed one further continuation
entry (`0222DE`), responsible for 388 fallback calls. The retained hint brings
the promoted native map to 1,800 ROM functions. Strict replay compared 8,402,408
scanline states with identical RAM, display lists, TGP/I/O timing and final
recorded RAM hash, and zero function fallbacks.

At 25,718 frames the same recording exposed 19 further entries and 4,351 fallback
calls. Adding those exposed six more entries (98 calls). All 25 hints are retained;
the promoted native map now contains 1,828 ROM functions. Strict replay compared
10,904,432 scanline states with identical RAM, display lists, TGP/I/O timing and
final recorded RAM hash, and zero function fallbacks.

At 40,896 frames the recording exposed another 21 continuation entries and 1,705
fallback calls. The retained hints bring the promoted native map to 1,851 ROM
functions. Strict replay compared 17,339,904 scanline states with identical RAM,
display lists, TGP/I/O timing and final recorded RAM hash, and zero function
fallbacks.

`make test-wingwar-recording` validates seed generation, recorded-input coverage, and
native/interpreter seed equivalence without inspecting pixels. Multiple human sessions
should cover different aircraft, weapons, views, deaths, continues, and progression.
Apart from the two runs kept as lockstep scenarios (below), neither recordings nor
copyrighted ROM data are added to source control by these commands.

### Wing War's Game Assignments

The experimental native launcher's default address map is now bundled at
`assets/games/wingwar/wingwar_map.txt`, copied from the boot/attract/human coverage map
described above (1,570 ROM functions, with the mutable RAM overlay range). This contains
addresses only, no ROM bytes. A normal `wingwar-native` launch no longer requires an
explicit local-map override. `make test-wingwar-native-map` checks the bundled map against
the interpreter through boot and attract mode. The bundled map also passed strict replay
of the current 52,263-frame human recording: 22,159,512 scanline CPU states, identical
RAM, TGP/I/O timing, display lists and camera hooks, and zero function fallbacks.
This does not establish complete
service-mode or all-gameplay coverage.

Two human runs are kept in source control as the `recording` and `complete` scenarios, as
SWA's are: `tests/games/wingwar/recordings/manual-playthrough.inputs` (40,896 frames, no
cheats) and `manual-complete-game.inputs` (36,542 frames to the end of the credits, with
invincibility through the UFO stage). Both record the EEPROM they started from; the shared
`input_replay::recorded_play` restores it before the cold boot (`auto_play::prepare`), and
`model1lock` now applies each frame's cheat flags to both machines. `make
wingwar-native-lockstep` runs boot, attract and both recordings strictly (registers every
scanline, RAM and picture every frame, the recording's final RAM hash); all four passed
with zero fallbacks (about 13 minutes). `make wingwar-coverage` replays them for the
recompile's hints (24,760 and 22,925 unique instruction addresses), so the generated map
no longer needs local `coverage-human-*.txt` files (they are still merged when present).

### Wing War as a native build

`wingwar_HOST_REC = native`: `make wingwar` now copies `build/bin/wingwar-native`, and the
release packages build `wingwar-native` (`tools/games/wingwar/release/game.sh`), as SWA and VR do.
`--interp` still runs the interpreter. The bundled map was regenerated with the two recordings'
coverage: the same 2,023 functions, plus 1,318 indirect-jump edges they reached. With it, `make
wingwar-native-lockstep` again passed all four scenarios (boot 700, attract 7,200, recording
40,896, complete 36,542 frames) strictly with zero fallbacks, and `make test-wingwar-native-map`
passed. The generated-C++ build has no RAM code, so its calls into `40D000..40E000` take the
interpreter; `wingwar_GEN_LOCK_FLAGS` is therefore empty (not `--strict`), and `make
wingwar-lockstep` compares registers, RAM and pictures with those fallbacks allowed. All four
scenarios were identical there too.

Native execution brings no speed gain yet. Headless replay of the 36,298-frame completion run
gave 218 frames/s native against 222 interpreted with drawing on (software rendering
dominates), and 1,046 against 1,177 with drawing off: the backend emits few instructions as
host code and calls MAME's handlers for the rest. Service mode is not covered by any scenario;
a path missing from the map falls back to the interpreter (correct, slower) and
`REC_VERBOSE=1` reports it. Appearance still requires a manual play check.

The desktop Game menu exposes six settings from the ROM's Game Assignments menu;
advertise sound is under Sound. None requires service-mode navigation. Difficulty is 1-8; expert mode time is
60-300 seconds in steps of 15; the four normal/VS life settings are 16-64 in steps of 4;
advertise sound is Off/On. A new player (no `eeprom_93c46.sav` yet) starts at
difficulty 1 instead of the ROM's 3: the host writes the ROM's own defaults record
(`0x3DAB4`, which the boot uses on blank saves) into the EEPROM with difficulty 0,
save count 1, its CRC and the backup copy, and the boot reads it as a saved block.
Existing saves keep their difficulty. Changes are staged until menu close, which resets the game;
the reset writes them, before the game boots and reads them. The items read the record
whenever the menu draws them, so they show "Not ready" only until the game has set up its
settings (a cold boot's first frames), and become changeable as soon as it has, without
reopening the menu. After a replay's manual handoff they can be changed too: the reset
first saves an active recording, whose RAM hash covers this record, and writes the new
values only after it; a replay's saves stay isolated from the player's.

Advertise sound uses the ROM's inverted boolean: persisted byte `0x40F818` is
0 for On and 1 for Off. The service-menu label pointers at `0x120E4` and `0x120E8`
confirm this ordering. The host regression checks both labels and both values across
reboots; persistence alone would not detect an inverted desktop label.

The ROM copies these settings from `0x40F800` to temporary menu bytes at
`0x40F920..0x40F926`. The host updates the same persisted fields, increments the save
counter, calculates the ROM's CRC (seed `0x000DEB00`, polynomial `0x10210000`), copies
the backup record, and packs the 128-byte block into the Advanced I/O EEPROM's words,
low byte first. Invalid records, out-of-range choices, and an exhausted ROM save counter
are rejected without changing the cabinet record.

Reboot validation exposed a board-level Microwire READ timing bug: the Advanced I/O
model omitted the dummy zero before the first data bit, so its BIOS read shifted words
and the game rejected saved settings. The model now emits that dummy bit and preserves
all 16 data bits. `make test-wingwar-host` checks ROM checksum acceptance, all seven
settings, boundary wrapping, unchanged unrelated fields, invalid input/record rejection,
replay protection, warm reboot and fresh-machine EEPROM persistence, and service-menu
dispatch. These are nonvisual checks; native service-mode coverage remains unverified.

### Wing War's play style

Wing War opts into the shared Game > Play style menu, just like VR. PC is the default:
startup tests run unseen, and the cabinet uses its own free-play mode. Arcade keeps
the visible boot screen and requires credits. Changing styles restarts the game.

The ROM's coin menu saves six coinage bytes at record offsets `0x0E..0x13`; selecting
entry 25 sets flag bit 7 and clears bit 6. PC applies those same changes, preserving
credit ratios and the separate start/continue costs. Arcade coinage is retained as
the six-byte hexadecimal `arcade_coins` setting and restored on returning to Arcade.
If no retained coinage exists, Arcade replaces PC free play with the ROM's first
coinage-table entry at `0x12C13`. Coinage and assignments share the same atomic record
editor, save counter, CRC, backup and EEPROM packing.

Wing War has no generic camera-RAM boot marker, so its host supplies a hidden-boot hook.
It observes the ROM's boot-busy byte at `0x40F004` become set and then clear, with a
nonzero phase at `0x40F006`; this also works after warm resets without accepting stale
RAM as a completed boot. Failure to finish within 900 frames is reported explicitly.
Replay bypasses play-style coin edits and retains cold arcade behavior.

`make test-wingwar-host` checks PC Start with zero credits, Arcade rejection without
credits and acceptance after coins, cold/warm hidden boot, default and custom coinage
restoration, persisted settings, unchanged assignments, invalid coinage rejection and
replay isolation. UI appearance remains a manual check.

### Wing War's Change view button

The cabinet has four view buttons: View 1-3 are system-byte bits `0x20`/`0x40`/`0x80` and View 4
is player-byte bit `0x01`. Like VR's camera and SWA's VR button, the host offers one Change view
control (default C and Y / Triangle). It is a host-only player-byte bit (`0x80`) that the host
clears before the frame runs and before the frame's inputs are recorded. Each new press reads the
game's current view from `0x40F380` (0-3 for View 1-4; `0x40F30B` holds the same value) and holds
the next view's cabinet button for six frames, so the game makes the change itself and recordings
keep the original buttons. The address was found by pressing each view button from the same
recorded gameplay frame and diffing RAM, then confirmed at four points in both committed
recordings. Smoke moved from C to V; a saved Smoke key still on C (`p1_key_button_3`) moves to V,
and other saved keys are kept. The four direct view bindings are gone; their saved entries are
ignored. `make test-wingwar-profile` checks the bindings and key migration, and
`make test-wingwar-host` checks the press sequence, wrap-around and that holding changes once.

### Wing War's model detail

The V60's object-list builder at `02FC30` asks the TGP for an object-to-view distance with command
`0x1F`. The result read at `02FC8E` is converted to an integer, shifted right by eight, and used as
an index into the model-tier table at `02FCBA` (`00, 01, 02, 02, 03, ...`). The selected tier is
stored in the object's draw-list entry. The later `0x1A` view checks are separate and are not
part of the model-detail selection.

Display > LOD defaults to Off and saves `lod = off`. Off substitutes the float distance `256.0`
at only that `02FC8E` read; after the V60's conversion and shift, it selects table entry 1, the
nearest single-piece model tier. Returning zero instead invokes compound-model handlers, including
collision-list bookkeeping, whereas tiers one through three draw a single model. On leaves the
original distance and tier selection unchanged. This keeps the arcade's
visibility checks and object culling in either mode.

The `0x1A` checks also apply a depth cutoff while building the V60's object list. Extending that
cutoff directly changes which objects the game submits; it is not renderer-only. An initial
attempt to expose it as Display > Draw distance was withdrawn after it caused additional nearby
objects to disappear in attract mode. That override remains withdrawn.

### Wing War's renderer-only scenery distance

Display > Draw distance now defaults to Full and saves `draw_distance = extended`; Arcade saves
`draw_distance = arcade`. Full supplements static scenery through `matrix_objects`, without
extending the V60's culling cutoff, drawing budget, collision lists, or TGP submissions. Aircraft
and other moving objects retain their original visibility; this is not yet an all-object distance
extension.

The scene's row table and byte counts are at `734C[R25]` and `7350[R25]`, centered on row 128 of
256. Each row references `count` ROM records with a `0x1C` stride: three position floats, a
visibility-test height, the model type at `+0x10`, and additional arcade bookkeeping. The model
table at `7354[R25]` has four pointers per type. `02FF48` uses the selected tier's model ID at
`+2` to index the texture/polygon/size table at `271484`, with a 16-byte stride.

The host observes actual single-piece (`02FF79`) and compound (`02FE99`) matrix submissions,
not merely the V60's candidate list: a candidate may never be drawn when the CPU budget runs
out. At the scenery-list terminator (`02FDF4`), it attaches every missing row record to the
first single-piece matrix, translated by the difference between the record's and anchor's
positions. The added objects use tier one, matching LOD Off's single-piece choice. The two
display-list buffers keep independent submission sets, and the setting is latched for each
scenery list so toggling it partway through cannot duplicate earlier submissions. Record keys
identify copies for smooth-motion pairing.

`make test-wingwar-draw-distance` runs 3,200 frames in each LOD mode, with distance toggles,
smooth motion, and reset coverage. Across four model tables, it checks the reconstructed
transforms against matrices the V60 actually submitted, exact texture/polygon/size selection,
and the absence of duplicate submitted records. Paired Arcade/Full machines retain identical
work RAM, battery RAM, CPU registers and PC, TGP cycle counts, and original display-list bytes.
These are nonvisual checks; attract-mode appearance still requires manual validation.

### Wing War's ultrawide polygon sky

Wing War submits its sky as a ten-face strip at polygon RAM word `0xA7`
(display-list object address `0x8000A7`, texture `0x5B471`). Its paired vertices
have X coordinates of -1000 and +1000; the Y/Z rows form the horizon colour bands
and the upper sky. Widening the viewport alone reveals the finite strip's ends,
producing black side wedges at 21:9, especially when the camera banks.

A Wing War renderer object effect extends only this RAM strip's X coordinates.
The extension uses the widescreen corner-to-centre reach relative to the arcade
half-width, so banked views are covered too. It leaves the Y/Z rows, camera matrix,
colours, clouds and other models unchanged; neither polygon RAM nor simulation
state is patched. The effect is disabled in 4:3 and non-wide scenes.

`make test-wingwar-sky` decodes real boot/attract display lists without rasterizing
images. It compares ray/triangle intersections at both viewport edges against an
infinite-width sky reference, including synthetic camera banks from -90 to +90
degrees. Horizon-boundary rays are excluded to avoid float extrapolation rounding.
The initial 3,200-frame check at 16:9 covered 154,791 sky-interior rays and filled 742 original gaps; at 21:9 it
checks 157,008 rays and fills 8,594 original gaps. It also checks unchanged horizon
coordinates, polygon/cabinet/work RAM, and exclusion of unrelated objects and narrow
scenes. Native/interpreter boot/attract equivalence still passes 7,200 frames with
zero function fallbacks. Appearance remains a manual check.

The distant land also has finite outer edges. Boot/attract display lists identify
two flat ROM strips: polygon `0xC6E0F` (texture `0x46A75`, eight faces) and
`0xC6D4D` (texture `0x46A68`, five faces). Their vertices lie at Y=-2, with
irregular interior contours and rectangular artificial outer bounds. The renderer
extends only coordinates exactly on those bounds, symmetrically by the widescreen
diagonal factor. Interior coordinates, height, normals, colours, detailed scenery,
ROM data and simulation stay unchanged. Both effects are disabled for 4:3 and
non-wide scenes, independent of the draw-distance setting.

The initial ground regression also decoded these strips' actual polygon links and checked their
ray intersections for the same bank angles. Previously covered side rays remain
covered, while 21:9 gains 335 city-strip and 310 coast-strip edge samples across
boot/attract. At 16:9 it gains 305 and 313 respectively. These counts measure
geometry, not pixels or visual correctness. The draw-distance regression passes
with both LOD settings, and native/interpreter boot/attract equivalence remains
unchanged through 7,200 frames.

Further manual checking found that the diagonal-proportional ground extension still
left a black horizon band. Counting added side coverage was insufficient: it did not
require the ground to reach the horizon. Ground perimeter reach is now derived from
the current camera's height above Y=-2, projection zoom, viewport diagonal and render
scale, placing the artificial outer edge within 1/8 render pixel of the true horizon.
The camera position is recovered from the object's actual render matrix, including
interpolated matrices. Only outer-bound coordinates move; interior contours remain
unchanged. Invalid camera/projection data produces an explicit fatal diagnostic.

These larger faces exposed cancellation in the shared frustum clipper's float
intersections. Its four plane intersections now calculate the interpolation parameter
and interpolated coordinates in double precision before storing float vertices.
This prevents viewport-edge gaps at higher render scales, without changing the
clipping planes or projection.

The strengthened nonvisual regression checks the renderer's actual clipped ground
quads against analytic ground-plane intersections outside the original perimeter,
including rays half a render pixel from the horizon. It runs 7,200 boot/attract frames
at 16:9/21:9, 1x/3x, and synthetic banks from -90 to +90 degrees. All 186,526 (16:9)
and 215,582 (21:9) sampled near-horizon rays remain covered; 354,604 of those rays
were missed by the previous extension. Synthetic checks also verify all four clipping
planes at ordinary and horizon-sized coordinates for 4:3/21:9 and 1x/3x. Original
coverage, interior contours and simulation remain unchanged. Wing War draw-distance
checks with both LOD settings and native/interpreter boot/attract checks for Wing War,
VR and SWA pass. This is geometry/state validation, not an automated appearance check.

An exact paused attract recording exposed a third ground strip absent from the earlier
matching rules: striped countryside, polygon `0xC7CA2`, texture `0x46AAB`, twenty faces.
It is flat at Y=0, with X/Z bounds -8192 to 10240. Its finite perimeter now uses the
same camera/projection-derived horizon reach, measured above its own plane. Stripe
boundaries inside the rectangle, colours and simulation remain unchanged.

Extending its narrow strips also exposed cancellation in the shared backface determinant.
Edge differences and determinant products now use double intermediates, retaining float
vertex storage and the original culling rule. The banked boot/attract regression covers
all three ground strips and excludes their intentionally invisible undersides.

The recorded scene is reproducible without a recording file: 4,183 cold-boot frames
with neutral buttons, centred flight controls and throttle 1 reproduce RAM hash
`fd7c1648feffc1fa`. The test also accepts an optional input-recording path. A geometry-only
GPU sink captures actual smooth renderer submissions through `render_parts`, without
drawing or inspecting pixels. At 16:9/21:9, 1x/3x and five interpolation fractions,
all 9,600 sampled ground rays from half a render pixel to eight logical pixels below
the horizon are covered; disabling the countryside extension misses 7,910.
Appearance still requires manual confirmation.

### Wing War's interpolation records and camera

Wing War previously used the generic model-order/proximity interpolation path. Repeated scenery
models and changes in submission order could be paired with another instance. VR avoids that by
recording each matrix's object identity and its camera; SWA supplies stationary-model information
and camera anchors to its generic fitting path. Wing War now uses VR's record-aware path during
flight scenes, rather than inferring a camera from repeated geometry.

The scenery matrix writers `02FF79` and `02FE99` reference their source ROM record through the
pointer at `R21 - 6`. They are marked as static world geometry. Moving-object writers `00394E`,
`003890`, `002682`, and `002A0C` identify their RAM record in R24, so a model change or a reordered
submission does not pair one object's parts with another object's. The shared `matrix_writer`
metadata now supports an indirect record pointer; existing games retain direct-register defaults.

Wing War has no identified world-to-view matrix in work RAM. At the high-halfword write of the
last matrix float (`02FFAE`), the host reads the completed single-piece scenery matrix and removes
the source record's translation. Its rotation and resulting translation are the camera used for
that list. The optional `draw_camera` callback supplies it to the existing record-based
interpolation. Each display-list buffer has its own camera sample. Zero startup matrices and
samples older than two video frames are not used: aircraft-introduction and other scenes without
current scenery retain the generic interpolation path. Resets clear camera and record history.

This enables the existing record-based camera-cut guard, camera-turn smoothing, and camera-follow
handling. The shared cut guard treats a camera move over 8 units a game frame as a cut, which suits
Virtua Racing's cars but not Wing War's fly-bys: the attract's opening canyon shot moves 8-12 units a
frame for its first second, and every list of it was drawn unblended, at 30 pictures a second.
`video_traits::camera_cut_distance` sets Wing War's limit to 64 units; its real shot changes jump 275
units or more. Static scenery, including renderer-only Full-distance copies, follows one camera motion;
extra copies keep their current anchor-relative offsets instead of blending unrelated anchors.
The arcade simulation, original display-list bytes, and 30 FPS default are unchanged.

The animated `YOU LOST` and `YOU WON` messages use scratch matrices outside the moving-record
range, but their glyphs move in view space, not with the scenery. Their eight distinct glyph
models use the existing foreground-overlay metadata, like VR's rotating `GAME OVER`. Each letter
blends from its own older on-screen pose, including the two occurrences of `O`, without inheriting
flight-camera movement. Newly appearing letters retain their current pose until a matching older
letter exists; the arcade animation and timing remain unchanged.

The forest waterfall's falling sheets swap ROM models every game frame. They're drawn through the shared
routine at `0x279a`, called from `0x38314`, with R24 holding a moving-object record. Without a known
writer, they had no owner: the new model couldn't pair with the old one, so they were drawn at the
newer camera's pose while the scenery followed the interpolated camera, and they wobbled against the
cliff. That writer and caller are registered as a non-camera-follow record writer. Each sheet now
pairs by its record and blends in world space with the scenery.

`make test-wingwar-interpolation` runs 3,200 attract frames with Arcade and Full distance,
checking recovered camera poses against completed matrices, stable moving-record pairing,
static-copy positions under the older camera, finite interpolated matrices, and camera/reset
fallbacks. Paired interpolated/non-interpolated machines retain identical RAM, CPU state, TGP
cycles, and original display lists. Synthetic checks reorder two objects with the same model,
introduce new scenery, and verify that a camera jump disables blending. Shared VR metadata,
camera smoothing, and visibility-retention checks can be run without pixel comparisons using
`build/bin/model1_video_test --record-interpolation`. Visual validation remains manual at 60 FPS.

The match screen before each stage has no camera, so it takes the generic path, where SWA's camera
move is fitted to the parts' places. The two planes spin in place, 22.5 degrees a list. By place they
sat on the fitted (still) move, and were blended from the camera's older pose of them, which lacks
their own turn: each plane held still for a list, then jumped. A part the fit carries by place whose
own axes turned over 5 degrees off the camera's move now blends from its own older pose. In the
recorded match screen each plane now turns an even 2.8 degrees each picture at 60 FPS. The
interpolation test checks a plane spinning among still parts after a known camera move.

On the same screen the background desert pans slowly while the STAGE, VS and plane-name letters stay
where the game puts them. Each letter sat within 0.3% of its depth of the pan's fitted move, so it
was moved with the camera like scenery. It drifted about 0.15 units over each list, then snapped
back: the letters shook. A part whose own place didn't change between the lists, where the camera's
move would carry it more than 0.1% of its depth, is now blended from its own pair. In the recording,
the flagged letter steps fell from 4,193 to 9, and those 9 are letters finishing their fly-in. The
interpolation test holds six letters in front of a panning background.

The "Take control!" screen just before play also has no camera. Its floor is 256 copies of one tile
in a single sloping plane, scrolling about 5 units a list. Fitted again by depth, the tiles alone are
the fit's points, and points in one plane leave their covariance singular. Newton's polar iteration
then didn't settle: it came out as a shear, one row 1.73 long, which fits the tiles' places as well as
the real move. Taking each tile's newer matrix back by it put the older pose about 150 units off, so
the floor jumped and slid back every few lists. The iteration's result is now kept only when it is
orthonormal (within 0.001). Otherwise Horn's quaternion, already used for nearly planar places, gives
the turn. In the recorded screen the floor now steps an even 1.25 units a picture, apart from the
game's own one-tile scroll wraps, which look seamless. The interpolation test scrolls a tile floor
like it across 50 lists.

The continue screen also lacks a captured camera. Its moving aircraft outnumber the stationary
hangar parts, so fitting their places invented a camera move that did not match the scenery or
the aircraft's own motion. Parts blended from displaced older poses, then snapped back at each
list. The Wing War video profile now names the hangar model (`0xD05A6`) as a `camera_anchors`
reference, using the existing stationary-axes path: the hangar gives the exact camera move and
the aircraft retain their own paired poses. A synthetic continue scene with four aircraft
regresses without this anchor. A non-rendering replay of the saved continue scene checked 18,303
aircraft and hangar matrices against their actual older poses, with maximum error 0.000012.
Appearance still requires a manual play check.

The ending's landing scenes (the Werewolf, Harrier and others settling by the hangars as the credits
scroll) had no captured camera either: the gameplay capture at `02FFAE` never runs there. They took
the generic no-camera path, where the camera whips round each aircraft at 4.8, 7.7, 13.8, 25.8, 36.1,
26.9 and 14.5 degrees a list. Its cut rules took the fast steps for shot changes, so each was held a
list and then jumped. The ending's hangar scenery comes from the loop at `03AF2F`. It draws each piece
of the ROM table `2FBC58` at a world position in `8/C/10[R24]`, all at one height, with fixed turns
and scale, then reads the matrix through `00268C`. When that read's last word is written (`0026D8`,
returning to `03AFA0`), the host keeps the piece's world position and its matrix's translation. From
three or more pieces it fits the camera by least squares: translation = R·position + T. The pieces'
fixed height leaves R's middle column underdetermined, so it is taken as the cross product of the
other two. The fit is used only when R is orthonormal within 1% and every piece lies within 5% of its
fitted place; in the recorded ending its error is about 0.0003. The credits lists now use the
record-aware path: the landing aircraft blend by record, and no part is left unblended.

That path's 25-degree cut still split the whip. `video_traits::camera_swings`, set only for Wing War,
exempts a turn from that limit while it carries on the previous step. The previous step must be at
least half as large, within 30 degrees of the same axis, and the eye move must stay within
`camera_cut_distance`. A lone 33-degree change of shot in the ending still cuts, as does a swing
reversing direction. In a non-rendering replay of the recorded ending, every list of the three
whips now blends. Flagged jerks remain only at the ending's eight real shot changes, at parts
starting to move from rest, and at parts within a few units of the eye. The interpolation test runs the whip's turn steps and checks that each
blends, and that a lone turn of the same size and a reversed swing cut. Appearance requires a manual
check of the credits.

The continue screen's purple starfield is tile map 2, not the hangar geometry. With backdrop
stretching disabled its patterned edges previously received black side fills. The map already
repeats every 16 tiles (128 pixels), so Wing War now opts its two tile priorities into the shared
1:1 map-wrapping path while that starfield is present. Recognition checks the tile range
`0x1C80`–`0x1DC1`, the first tile, all 48 visible rows' 16-tile repetition and the unscrolled,
unsplit layout; other artwork still keeps its original backdrop rules. The 4:3 path is unchanged.
Source-coordinate tests at 16:9, 21:9 and 32:9 check that every destination column samples one
original map column, wrapping at 512, rather than stretching. A replay of the saved continue scene
passes the same coordinate checks and its final RAM checksum; appearance needs manual validation.

`make test-wingwar-lod` runs the local World set for 1,450 frames in both modes. It checks that both
reach 3D output, the Advanced I/O BIOS signature remains present, and Off draws more polygons.
The observed totals were 6,467,959 quads with LOD Off and 1,587,059 with it On. This is a geometry
count regression, not an automated rendered-image comparison.

Wing War's aircraft-introduction artwork uses both tile priorities of the background map.
The generic widescreen default stretched the opaque pass but left its high-priority tiles
centered, superimposing differently positioned pixels and making the colors look corrupted.
Its video profile now disables backdrop stretching: the 2D artwork keeps its arcade alignment,
with black margins instead of wrapping the scrolling tile map or continuing edge colors into
the sides. Register inspection shows maps 0 and 2 use line scrolling for the aircraft panel
on rows 80 through 303, with stationary rows above and below it. Only that panel's margins
are clipped on layers 0, 1, 4 and 5 when line scrolling is enabled, including row-edge
continuation in whole-frame and separate-parts rendering. Top and bottom artwork retains
its side extensions; 3D scenes still widen.
Palette conversion and tile decoding are unchanged. Validate the aircraft introductions
manually in 4:3 and widescreen, checking background colors and priority alignment; automated
visual comparisons are not used. The profile test checks that backdrop stretching stays disabled,
the centered scrolling panel has the expected layer mask and row bounds; this does not establish
visual correctness.

Rows a transparent layer covers edge to edge (a "curtain") are carried out across the widescreen
sides. Normally each row repeats its edge pixel, which is right for a black curtain but turned the
mode-select screen's green panels (layer 5, rows 208–343) into horizontal streaks. Their tile data
shows the panel is two 248-pixel halves built from the same pens, shown in two palette banks (1C–1F
and 21–24, swapped as the selection changes); the darker bank merges some of the lighter one's
colours, so the pixels alone cannot tell this recolouring from a letter missing in one half. Wing
War's profile therefore sets `repeat_curtains`: while drawing such a layer the tile renderer records
each pixel's source (per thread, as layers draw in parallel), and `find_curtains` takes a row's
smallest period over which the pens repeat exactly across all 496 columns. A row whose pens do not
repeat keeps the edge pixel only where the art is one colour for 8 columns in from both edges (a
black curtain; the panel's bottom strip at rows 344–383, black at its edges; the sliding banner, a
bar with its letters inside). A run of such rows with any row that isn't (a picture: the match
screen's backdrop on layer 0, rows 0–188, whose edges are solid on only 12 of its 185 rows) leaves
the sides alone, rather than stretch the picture's edge into streaks.

Each band of rows sharing a period is then drawn on across the sides, from the period beside each
side and so in that side's palette. Where the colours repeat as well (stripes, a backdrop repeating
every 128 pixels) the period simply wraps. The panel's art does not: each half's last column does not
lead into its first (85% of rows differ there, against 38% between neighbouring columns), a join the
arcade hides behind its palette change. Wrapping it left a hard seam at each arcade edge. So
`stitch_pattern` joins copies as image quilting does: copies `q` columns apart, cut along the path
through the rows (moving at most four columns a row) along which the joined pens differ least, across
the cut, along both diagonals (the streaks' direction weighted most) and against what the copy
covers. The cut starts up to 96 columns inside the arcade's background, where the copy replaces the
original. On the recorded panel the left side stitches every 135 columns and the right every 102, and
the colour changes along the streaks, across them and along rows match the arcade's own halves (0.9,
8.7 and 4.5 on the left; 0.5, 4.0 and 2.1 against 0.5, 4.4 and 2.3 on the right), with no column
standing out. The search takes about 30 ms, the two sides at once, the first time a band's pens are
seen; its results are kept by those pens, so the selection swapping palettes reuses them. The CPU and
GPU-parts paths draw the cached layer as it is. The sky test checks synthetic tiles without
rendering: plain rows and a bar with letters keep their edge, stripes wrap, a picture and a panel
with art at its edges get no curtain,
streaks repeating every 120 columns but cut at 248 continue exactly in each half's palette, and a
stitch of art that does not repeat joins better than the plain wrap.

Full distance also adds cars outside the arcade's camera-specific cell mask in player and Live Monitor
views. The original drawing checks at `FEF9F3`, `FEFDB2` and `FEFE08` remain untouched: admitting cars
through those CPU loops changes emulated timing. Instead the renderer attaches missing active cars
to the same world matrix as the extra scenery, using the position, suspension height, yaw, pitch and
roll used by `FEFB8F`. Already-visible cars and the camera's own player record are excluded, avoiding
duplicates. "Already visible" means the cars `FEFB8F` actually put in the display list being written
(its parts reach `FF8500` from `FEFC3C`, `FEFCA4`, `FEFCE6` and `FEFD18` with the car in R19), not the
mask read again at the scenery: `FF7C40` rebuilds the mask between the car pass and the scenery, so a
car crossing a cell edge was otherwise drawn twice, or for one list not at all. All 16 car records are considered. With LOD Off, each additional car repeats the
full-detail path at `FEFC3F`: the shadow (`2E06A0`, flattened by the pitch and roll cosines), the body
(`record+AC`) and the wheel set chosen from `FF13B9` by `record+B4`. Each part gets a stable key, so
smooth motion pairs it across frames. A replay camera can then follow or pass a car crossing the live
camera's cell mask without the car switching models. With LOD On, the additional cars use the
arcade's one-piece distant model (`record+A8`), matching its own distance choice. Arcade distance adds
no cars.

The car-distance regression compares otherwise identical machines with and without only these host
objects, with LOD and smooth motion on and off. It requires changed rendered pictures alongside exact
RAM, battery RAM, CPU-register and audio equality, on interpreter and native backends:
`build/bin/vr_gameplay_test build/vr --car-distance` (or `--car-distance-native`).
The solo linked-monitor regression also checks that both views receive the additional cars.

The desktop's Display > Draw distance choice defaults to Full, saves the choice in VR's settings, and applies it to
the next list without restarting. Updated regression assertions cover all 256 camera cells,
nearest-first additional objects, unchanged ROM/RAM and Arcade budgets, and CPU/register equality
between distance modes during real-ROM runs. The ROM-free test checks budgets that stop after the
first cell, exactly at a cell boundary, beyond the whole selected list, and a budget already exhausted
before scenery begins. With local ROMs,
`build/bin/model1_video_test build/vr --scenery-distance` checks the Beginner and Acropolis grids and
race starts, including the Beginner impact models, with LOD and smooth motion on and off:
every course-table object must be submitted exactly once, including
objects from cells skipped by the arcade's budget. This is an automated coverage check, not visual
verification.

Animated trackside props have their own visibility gates. Each handler tests its record's cell
at the handler's address plus `0F`. The Bay Bridge rides (`FFD77A`, `FFD928`, `FFDABA`), flags
(`FFC1B2`) and Acropolis's sailboats (`FFBF7B`) test `501AA0..501ABC`. Windmills (`FFB769`),
start/goal banners (`FFB0EB`), roadside light poles (`FFAAC4`), the building beside the windmill
(`FFB679`), tall palms (`FFDC4D`) and Big Forest's arrow boards (`FFD0E2`) test `501AC0..501ADC`.
A gate controls more than the drawing. Behind it, the handler steps the prop's animation, runs
its collision queries and submits its models, which changes the submission counters at `501124`,
`5011A0` and `5017F4`.

An earlier version made these reads return a full mask in Full distance, and it gave the added
collision queries a far result. The CPU then ran the hidden props' code. Their animation, the
submission counters and the frame timing differed from Arcade, and the whole-RAM comparison in
`vr_gameplay_test` failed at frame 277, when 21 palms outside the mask started their first attract
race.

Full distance now reads the masks unchanged, and no collision result changes. The read hook
only notes each gate's result for its record. The gates run before `FF7C1E` selects the cells,
so at `FF7DC5` the update's list is complete. At the first static-scenery matrix, the renderer
draws each culled prop from its record as host-only metadata, as it does for barriers and boards.
It follows the handler's TGP commands (translate, scale and the rotations about X, Y and Z), its
model and animation tables, the rides' fixed positions and the scene-enable byte at `501A35`.
A prop that the CPU drew is not drawn again. Banner and arrow-board copies also use the camera-facing light
`(0, 0, 1)` used by their arcade draw, rather than inheriting the scenery matrix's light;
otherwise their shading changes abruptly at the visibility boundary. This only changes polygon
shading, not the scene's ray-traced light or shadow casters. Tall palm copies, including the
trunk and falling fronds of a struck palm, instead use the light in their record's viewport
descriptor, as their arcade draw does. Smooth motion interpolates between the previous and current
copy lights; short palms keep their existing scenery lighting.

**A far prop does not move.** Its handler does not run, so its animation does not advance: a far
windmill, palm, banner, flag, sailboat fleet or ride stays in its last pose. It moves again when
it enters the arcade's mask, where the CPU draws it as before. A struck palm that leaves the mask
keeps its shake angle and its falling fronds from the record.

The last pose is the pose that the CPU drew, not the record's next step. A banner, a flag and a
palm step their frame counter after the draw, so the copy draws the frame before the counter.
The windmill, the wheel, the rides and the fleet step before the draw, so the copy draws the
counter as it is. An earlier version of this branch drew the next step for a culled copy: at the
visibility boundary, a banner, a flag or a palm jumped one frame forward, and the windmill and the
rides one step back. The pose tests now also follow each record from its last drawn update to its
first culled update, and they require the same matrices and models in both.

The Acropolis fleet reuses five boat models across ten boats in one record. When a fleet
returns from renderer-only copies to arcade submissions, smooth replay keeps every older
copy and pairs each new submission to the closest matching copy in world space. Pairing
only by record and model collapsed the repeated boats onto the first copy, pulling boats
away from their proper positions during interpolation. The nonvisual regression
`build/bin/vr_local_host_test build/vr --replay-boats` drives the Expert course across
visibility transitions and checks all ten submissions, the repeated models' separation at
quarter/half/three-quarter fractions, unchanged RAM and zero replay CPU calls.

Each part's matrix is attributed to its R25 record rather than a stale car record for smooth motion.
The Expert course's roadside advertisement uses the same ownership at caller `FFB607`; otherwise
the camera-follow interpolation for the stale car makes the sign move as the camera turns.
`build/bin/model1_video_test build/vr --expert-billboard` checks its retained matrices against the
interpolated world camera at several fractions of real Expert-course lists. Inside the mask, these
props' drawing calls still bypass the submission-budget comparison in Full mode, even with LOD On.
That bypass changes the CPU's work with LOD On. The whole-RAM comparison runs with LOD Off.

Acropolis's sailboats circle and bob only while their gate passes. For a culled fleet, the
renderer draws each of the ten boats from its place and model tables, its share of the fleet's
turn, and its bob height (the TGP's product of `-0.00075` and the wave table). The CPU's copies
keep the budget bypass for caller `FFC0A1` and R25 matrix ownership.
`build/bin/model1_video_test build/vr --acropolis-boats` selects Expert-only attract mode on both
CPU backends, with LOD and smooth motion independently on and off. It checks that the CPU draws
the fleet for each passed gate and that the renderer draws ten boats for each culled gate. It
also checks visible boat pixels in ultrawide near the final lakeside curve, the renderer's poses
against the CPU's matrices of visible fleets, and car simulation state against Arcade distance
at matched completed scenery lists.

The renderer's poses are checked against the CPU's own matrices. For each prop that the CPU drew
in an update, the test poses it from its record as drawn, and it compares that pose with the
matrix in the smooth-motion list. Every compared part matches within 0.01.

`build/bin/model1_video_test build/vr --attract-scenery` runs 6,000 attract frames per configuration
on the interpreter and native backend, covering both distance settings and smooth/detail modes.
The original three-part check at `FFD928` covers the large wheel, not the windmills; checking its
submissions alone missed the windmill and banner culling. The expanded regression checks actual
pixels from windmills, banners, flags, light poles, palms and the windmill's neighboring building beyond
their original visibility masks, including 86
rear-facing distant-banner samples with smooth motion. It also compares all 16 cars' positions,
speed, progress and collision state at 2,859 matched simulation updates.

Of 990 windmill gates, 821 fail: the renderer draws both windmill parts for each of them
(1,642 copies). Light poles fail 11,164 of 12,608 gates, the neighboring building 821 of 990,
and palms 18,415 of 20,790. The renderer draws exactly one copy of each part for each failed
gate. The smooth checks detect visible distant poles in 62 pixel samples, the building in nine
and palms in 125. Every pose of these props that the CPU drew matches its record pose. The
counts are 338 windmill parts, 685 banners, 4,576 flag parts, 1,444 poles, 169 buildings,
2,375 palms and 408 arrow boards.

The wheel check also compares the three Bay Bridge rides' poses, and it requires one renderer
copy of each wheel part for each culled gate while the rides run. In 6,000 attract frames, 658 of
677 wheel gates fail, the renderer draws 1,974 wheel parts, and all 11,657 compared poses of
animated props match. Arcade mode is unchanged.

Three more props test `501AA0..501ABC` at their handler's address plus `0F`: the roller coaster
(`FFD644`, drawn at the fixed position `FFD73A` and turned by its record's yaw), the light pole
with a pass-by sound (`FFABE0`) and the Expert course's roadside advertisement (`FFB57E`). They
were missing from the supplement list. A replay that followed a rival showed the coaster only
while the player's mask included its cell, so it disappeared and reappeared. The renderer now
draws these from their records. Their draw callers (`FFD72B`, `FFACB3`, `FFB607`) own their
matrices for smooth motion and bypass the submission budget in Full mode like the other props.
The advertisement's arcade draw turns the specular term on (command 7). The renderer's copy
keeps the scenery batch's setting, so a culled advertisement can lack a highlight.

The attract and race demos never make the player's mask pass the coaster's or that pole's gate.
`build/bin/model1_video_test build/vr --direction-signs` therefore first runs a 6,000-frame
Beginner race with both gates forced open (test only). It requires more than 1,000 opened gates
and compares every CPU pose of the two props with its record pose: 1,332 coaster and 3,996 pole
poses match. `--acropolis-boats` checks the advertisement on the Expert course: the renderer
draws 692 culled copies, and all 71 compared poses match. Two struck, tumbling props
(`FFB8AA`, which tests `501AC0` at `FFB8C0`, and `FFBBE4` at `FFBBF3`) are still not
supplemented.

The fixed arrow boards at Big Forest's pit exit have their own wide-mask gate at `FFD0E2`.
The renderer draws a culled board from its translation, three rotations and the handler's
doubling scale. The CPU's copies keep the drawing-budget bypass at caller `FFD19C` and R25 matrix
ownership. This handler has no collision queries. `build/bin/model1_video_test build/vr --direction-signs`
checks 6,000 frames including a Beginner race on both backends, with smoothing and LOD alternated.
It verifies the board gates, the renderer's copies of the culled boards, visible distant boards
in active-race pixel samples, and unchanged simulation at matched updates.
`build/bin/model1_video_test build/vr --arrow-copy-lighting-rom` checks original and copied
board lighting in a Beginner race, with and without smooth motion.
Breakable boards keep their original gate at `FFCC8C`: it freezes impact detection, motion,
breakage and sound together outside the arcade mask. Full draws their meshes through the
host-only scenery supplement at every distance, using each board's saved translation, three rotations and
animation offsets without executing any extra board logic. Supplemental objects carry an
optional local transform and owner; the renderer composes it with the current camera, and
retained-list hashes include the saved pose. The original drawing calls still run, with R25
ownership at caller `FFCEC9`, but Full hides those copies to avoid a rendering-path handoff.
Stable board keys also pair their saved poses for interpolation. The direction-sign regression also
compares every breakable board's state bytes at matched simulation boundaries in races and
attract mode, and checks actual distant-board pixels across both backends and motion modes.
Full distance also bypasses the drawing budget for `FFCEC9`, so a board already inside the
arcade visibility mask is not lost when the budget is exhausted.
Static coverage is checked against
the course table captured when its list was written, not the next scene's table during camera cuts.
The smooth Full runs retain every static course object across all 2,186 scenery lists.

The striped Medium-course barriers use the collision-bearing visibility gate at `FFD36D`.
Full distance draws their base and rotating arm from their saved poses at every distance without changing
that gate or running extra collision logic. The original calls still run with R25 ownership and
budget bypass at `FFD5D3` and `FFD603`, but their geometry is hidden in Full mode. This keeps
both barriers and breakable boards on one rendering path across visibility-mask boundaries.
Transformed supplements compose their local rotations with both lighting endpoints, rather
than shading their normals using the parent camera matrix alone. Keyed supplemental poses are
paired for smooth motion. `build/bin/model1_video_test build/vr --barrier-distance` checks
both parts and breakable boards against the game's matrices, visibility, interpolation, lighting
transforms and unchanged simulation in attract mode and a Medium race, with smoothing on and off.
Arcade distance retains the original visibility behavior.
The short palms beside Medium's checkpoint use a separate handler (`FFACF0`) from the tall,
wind-animated palms. Its visibility gate at `FFACFF` also freezes collision and knock-over
animation, so Full renders its saved position and X rotation through the same keyed supplement,
without bypassing that gate. Original copies are hidden only in Full mode; caller `FFAEAD`
uses R25 matrix ownership. `build/bin/model1_video_test build/vr --palm-distance` also checks
these palms' distant submission, matching upright and tilted poses, interpolation and unchanged
simulation on both backends.
Supplemental collidable scenery observes the active-record bit checked by the game's
dispatcher at `FE1C09`. Inactive records can retain a previous course's handler and pose;
rendering them would leak Medium-course palms and other props into a later Beginner race.
When a supplemented part enters the arcade visibility mask, record-based interpolation can
start from its previous supplemented pose instead of jumping to the newly submitted matrix.
`build/bin/model1_video_test --record-interpolation` covers that handoff.

The initial 7x7 implementation was validated with the gameplay regression, which checks boundaries and masks,
then compares actual rendered polygon counts at matching cameras using local ROMs on the interpreter and native
runner. In the 6,000-frame Beginner run, 2,361 matching-camera frames draw more geometry, with up to 1,589 extra
quads; the ranking's camera can now see the distant suspension bridge that the arcade culls.
The same test passes AddressSanitizer; Arcade's comparison picture matches the pre-change runner byte for byte.
Native lockstep still passes VF's 18,000 frames and both 22,000-frame VR course scenarios with Extended enabled.
The native desktop menu was also checked through both choices and a saved Arcade choice across a relaunch.

## VR's model detail (LOD)

Display > LOD defaults to Off and persists as `lod = off` in settings. Off keeps the near-detail
car bodies and separate wheels throughout the arcade's visibility range; On restores its distance-based
models. Static scenery already has a single detail level in its course-cell records, so it
remains full detail in both modes. Full draw distance additionally shows cars beyond that range
using their complete distant models, independently of LOD.

The TGP still executes its original program. Only the completed distance results read at
`FEFBF5` and `FF0D3B`, the two car-rendering detail decisions, are treated as near when LOD is off.
Collision, proximity and other TGP results remain unchanged. The normal model and damage
selection code still runs, retaining car colours, animation and crash geometry.

Full detail also bypasses the submission-budget comparisons at `FF848A` and `FF84A2` through
a read override; the stored budget and the per-object command sizes are unchanged. Otherwise,
more detailed cars could consume the arcade budget before scenery or other cars are submitted.
The renderer-only full-course supplement follows the same budget policy to avoid duplicates.
Changes apply to newly built lists without a restart.

### Rival cars

Display > Quality > Rival cars defaults to Arcade and persists as `rival_cars = arcade|player`. Player
substitutes, at draw time only, the player's detailed body for a rival's near bodies (`FCD395` row
fields 0 and 4 → `FCD195` field 4) and the player's far body for its far body (field 12).
Both use player livery 5 as a template, whose paint pens (`1E6`/`13`/`1F`) are distinct from
the chassis. Each painted face's centre is matched to the nearest painted surface in the rival's
original near body, preferring similarly oriented normals (dot product at least 0.25). Distance
is measured to the surface's two triangles, not just its centre. If no similarly oriented surface
exists, the closest painted surface of any orientation is used. Chassis faces are excluded.
The per-face mapping is cached by source/target descriptor pair and retains texture RAM indices,
so subsequent material uploads still apply. The surface hook copies the original rival material's
exact palette index while retaining the target face's lighting flags and reflection classification.
This transfers multiple paint colours and their approximate locations, but differing geometry
and face sizes mean the original colour boundaries cannot be reproduced exactly.
Only AI car records are affected; no RAM, ROM, display list
or collision state changes, so replays and Live Monitor synchronization are unaffected. The rival
table's other models (wheels, shadow) are unchanged.

`make test-vr-gameplay` covers defaults, toggling, reset retention, scoped distance/budget reads,
and scenery coverage under both budget policies. With local ROMs,
`build/bin/vr_gameplay_test build/vr --lod` (or `--lod-native`) compares rendered detail while
checking car positions, speed, track progress and collision state against arcade LOD on every
frame, then verifies that switching LOD back on restores matching polygon counts.

### Rival pass-through cheat

The Cheats menu's Pass through rivals option is off by default and resets when the game restarts.
It is available in standalone Normal races and solo Grand Prix, and unavailable in split-screen and
other linked multiplayer, including before a connection is established; its previous setting resumes
in single-player. Solo Grand Prix uses a single-racer link and remains eligible.
The player's car collision routine checks a TGP proximity result at `FEB5DB`; a set sign bit
marks a candidate for further geometry and impact tests. When the option is on, the host clears
that bit only for active player/rival car records. AI steering, track, scenery and wall collision
queries are unchanged. With local ROMs, `build/bin/vr_gameplay_test build/vr --rival-pass-through`
compares a playable qualifying race with and without the cheat: it requires actual rival contacts
in the baseline and none in the cheated run, and checks native/interpreter RAM parity every frame.

### Extended time cheat

Extend time limit adds 30 seconds to the race clock when a player race starts and at each checkpoint
while enabled, capped at 999 displayed seconds. Turning it off leaves already awarded time intact.
It is off by default, resets with the game, and is unavailable in split-screen and linked
multiplayer. Like rival pass-through, it remains available in standalone Normal and solo Grand Prix.
The option is recorded per frame for deterministic input replay.

The clock at `50116C` uses 32 ticks per displayed second. The host observes completed writes at
`FE401A` (race initialization) and `FEA426` (the player's checkpoint bonus), only in the respective
player-race phases. With local ROMs, `build/bin/vr_gameplay_test build/vr --extend-time` compares a playable
race's initial and checkpoint clocks against the baseline and checks native/interpreter RAM parity.

## VR's crash livery

Standalone car-colour selection replaces the player's normal model pointers, but the arcade's
collision and recovery routines also select red-only models directly (`FD377A` and `FD4A39`).
Applying the normal pointers at frame end cannot stop those models appearing in a list already
written that frame.

Object effects now receive the matrix's recorded owner, including when smooth motion is disabled.
For the standalone player only, VR remaps the red paint materials (`02`, `EE`, `F6`) on those
models to the selected livery's B0 body paint (texture slot 1). Geometry, damage animation,
non-paint materials and lighting flags are unchanged. Opponents, linked-cabinet mode, attract
scenes and the default red livery are excluded.

`make test-model1-video` checks every texture-word value against all seven non-default paint
selections. With local ROMs, `build/bin/model1_video_test build/vr --crash-livery` injects the
three arcade impact states and checks actual rendered material callbacks with the interpreter
and native recompiler, with smooth motion both off and on. It verifies green paint, unchanged
detail materials and opponent appearances, and that all three original impact models still draw.

## VR's foreground SEGA logo

The spinning blue SEGA logo is screen-space 3D, not scenery. Sorting it into the world's polygons
let close-up cars paint over it during attract mode, with either draw-distance setting and with or
without smooth motion. A car crossing the eye could even retain a negative sort key after clipping.
Correcting only negative keys was insufficient: a close car's positive key could also precede the logo.

VR now identifies its logo model in `video_traits::foreground_objects`. The shared sorter draws those
objects after world geometry, keeping their own depth order and preserving the foreground flag through
clipping. World depth keys, car/scenery ordering and other games are unchanged; CPU and GPU rasterizers
consume the same sorted sequence.

`make test-model1-video` checks foreground ordering and flag preservation through clipping without ROMs.
With local regions, `build/bin/model1_video_test build/vr` checks the affected close-up attract views
with both distance settings and both motion modes, plus enlarged and widescreen rendering. It compares
the full picture with an isolated logo, requires every visible logo pixel to survive, reproduces missing
pixels when the foreground rule is disabled, and checks that pixels outside the logo are unchanged.
The six ROM-backed cases cover 552 views. A hidden native-host run at 2x widescreen also drew 4,187
Metal pictures, checked 140 against the CPU with zero differences, and reported no GPU errors or fallbacks.

Specular highlights are rejected when the polygon normal faces away from the light. Without that
check, the reflection formula produces a second highlight on the spinning logo's reverse side,
briefly washing out its dark shade. `build/bin/model1_video_test build/vr --logo-shading` checks
reverse-facing logo pixels in original-frame and interpolated pictures; the unit tests also check
that front-facing highlights remain enabled.

## VR's animated palm ownership

Animated palms use the same matrix-writing instruction at `FF8500` as cars, but their own object
record is in R25. R19 still points to the last car tested for a collision. Treating every use of
that writer as a car part paired palm animation frames with car parts; when models or part counts
changed, interpolation could carry a palm along with the car instead of keeping its own motion.

Matrix-writer metadata can now qualify a writer by its return address at SP. VR lists the five
animated-scenery call sites using R25 before the ordinary R19 writer. Car, pit-crew and static-world
ownership keep their existing rules. This changes only smooth rendering metadata, not game logic,
ROM code or draw distance, and the original palm animation remains.

The video regression checks all five caller overrides, the car and world fallbacks, and a changing-model
palm beside a car gaining a part. Its old shared-car ownership reproduces a 2.5-unit midpoint error;
separate ownership keeps the palm on its own path. With local ROMs,
`build/bin/model1_video_test build/vr --motion` checks early-attract palm records and interpolation with both draw-distance modes, then
compares native and interpreter ownership and 2x widescreen pictures through the affected sequence.
Both distance modes pass 347 views and 2,109 palm-part pairings each; 142 native/interpreter
in-between pictures match pixel for pixel, without interpreter fallback. The foreground-logo and sky
regressions still pass.

The Medium-course cows also use R25, while R19 still identifies the player car. Their four
drawing callers (`FFC831`, `FFC8E6`, `FFC9B1`, `FFCA7C`) are tagged as animated scenery, including
the additional cows in grouped draws. This preserves their own motion and animation-model
changes while following the shared interpolated world camera, rather than the car's screen-space
blend. `build/bin/model1_video_test build/vr --cow-motion` checks ownership, animation swaps,
grouped poses and fractional camera-relative positions on the interpreter and native backends.
The metadata regression also covers the third grouped-cow caller.

Full draw distance also draws cows through the host-only scenery supplement at every distance,
hiding the original draw copies but leaving the visibility gates at `FFC374` and `FFC39E`
unchanged. Saved poses preserve each group's one, two or three cows, calf scale, pitch, yaw,
formation offsets and all 16 animation models. Stable per-cow keys pair poses across animation
swaps, so entering the arcade visibility mask does not switch rendering paths.
`build/bin/model1_video_test build/vr --cow-distance` checks distant submissions, original-pose
agreement, duplicate suppression, lighting transforms, interpolation and unchanged cow/car
simulation in attract mode and a Medium race, on both backends and with smoothing on and off.
Arcade distance retains the game's original cow visibility.

## VR's language setting

VR now adds Language to the shared Game page, while Draw distance stays in Display. The choice is
staged until the menu closes or Reset game is selected, and a pending choice is also saved at quit.
Toggling back to the original language does not restart the game or change an existing U.S. region.
Japanese selects the arcade's Japan
country; English selects Export. Existing settings keep their language until the player changes it.

The country is the low byte of EEPROM word 13, copied to `40DC9B` at boot. Both VF and VR use the
SEGA header and byte-swapped CRC-16/CCITT, but VF checks words 8-63 while VR checks words 5-63.
A shared EEPROM editor preserves this distinction and both the real I/O board's native words
and the stand-in board's big-endian bytes. Language edits leave the other assignments and rankings
alone. ROM-free tests cover both layouts, checksum coverage, invalid choices and U.S. preservation;
the local-ROM language regression checks reset persistence in interpreter and native execution.

## VR's Standard steering assist

The original wheel input remains available as **Arcade** (formerly Linear).
**Standard**, now the default for both local players, replaces the earlier
Exponential-only option with a host-side assist in
[`src/games/vr/controls.h`](../src/games/vr/controls.h). It combines a nonlinear
stick response, speed-sensitive range and a timed steering accumulator. This is
independently chosen tuning, not reverse-engineering of M2's Switch port: neither
its implementation nor its constants have been verified here.

The calibration matters as much as the curve. The arcade routine at `FE6776`
subtracts the wheel's center (`0x80`), ignores the first five input units, and
reaches full steering at a displacement of 80, before the host's 0-255 axis
reaches either endpoint. Limiting only the raw axis would therefore leave some
supposedly reduced settings at full in-game lock. Standard instead accumulates
normalized calibrated steering, then inverts that dead zone and saturation to
produce the I/O-board input. The arcade physics and calibration routines are not
modified.

For normalized signed stick input `x` and speed fraction
`v = clamp(speed_kmh / 320, 0, 1)`, the target is
`x * (0.5 + 0.5 * abs(x)) * (1 - 0.25 * v)`. Thus 30% stick gives about
19.5% steering at rest; the available calibrated range falls from 100% at rest to 75% at 320 km/h and
above. The host reads the integer speed at `0x400d14`, already used by the
qualifying driver, rather than assuming a floating-point physics velocity.

Each update moves the accumulator toward the target by at most
`(8 - 3 * v) * dt`, in normalized center-to-full-lock units. Analog centering
and countersteering (a smaller-magnitude target or one across center) use twice
that rate. It is also clamped
to the current speed's range, so accelerating cannot retain an old, wider lock.
`dt` follows the Model 1 board frame duration, `656 * 424 / 16000000` seconds,
not the display's 30/60/120 FPS setting. Repeated sampling at the same machine
frame does not advance it. Each cabinet's host owns its own history, cleared
after boot.

Keyboard and D-pad presses feed -1 or +1 into the accumulator, taking
priority over a simultaneous stick deflection. Holding ramps toward the current
limit; releasing with a centered stick ramps back to zero; reversing ramps
through center. Short taps separated by releases build intermediate steering
instead of repeatedly snapping between full lock and center. No separate tap
detector or PWM oscillator is needed. Arcade retains instant digital steering.
Digital inputs retain the original stronger tuning: range `1 - 0.55 * v` and
rate `6 - 4.2 * v`, with no centering/countersteering boost. This digital mode
persists after release until centered, so lifting a button cannot accidentally
switch to the faster analog return. A non-neutral analog input takes over when
no single digital direction is held; entering a menu, booting or selecting
Arcade clears that history.

The initial shared signed-square curve, 45% top-speed range and slow reversal
felt too rigid during the user's analog-stick playtesting. The lighter analog
tuning above addresses that feedback without weakening the digital filter.
At 320 km/h, half stick now yields about 28% steering rather than 11%, and tests
require centering within 120 ms and a full opposite-lock reversal within 250 ms.
Those are filter timings, not measurements of the car's yaw or tire response.

Pedals are unaffected. Course selection and initials entry bypass the assist,
retain their original tap/repeat behavior, and clear the steering history.

Both desktop menu paths expose Arcade/Standard. Per-player `steering_curve`
settings save as `arcade` or `standard`; old `linear` values load as Arcade and
old `exponential` values load as Standard. Missing settings use Standard.
[`tests/games/vr/profile_test.cpp`](../tests/games/vr/profile_test.cpp) checks
calibrated range, monotonicity, symmetry, speed scaling, bounded ramp/release/
reversal, repeated taps, simultaneous analog/digital input, sampling-rate
independence, menu bypass, defaults and settings round trips.

Validation run:

```sh
make -j4 test-vr-profile test-swa-profile test-vf-profile vr-native
build/bin/vr_profile_test build/vr
```

The ROM-backed run confirms course taps into a Medium race and `SDK` initials
saved after a qualifying finish, with Standard enabled for menu input. These
checks establish the filter's numerical behavior and preserved navigation, not
handling quality: the scripted qualifying driver does not race through this
assist. The revised analog tuning still needs controller playtesting and
corner/drift tuning; comparison with the Switch port remains unverified.
Standard does not guarantee traction or prevent
every spin-out.

## VR's CPU speed

Other cars in VR sometimes jumped sideways. Car
positions in RAM were smooth, but the game updates cars 0-7 in one loop that ran across a video-frame
boundary; the boundary's place drifted, so a car was sometimes updated after the 3D list was built and
drawn one step behind its neighbours. In 3,000 attract frames car 4 changed phase 117 times. Raising
the emulated V60's speed moved the boundary through the loop (car 5 at 1.1x, cars 6-7 at 1.25-1.33x)
until, from 1.5x, every car kept a steady phase over 6,000 frames apart from scene cuts.

MAME's V60 charges 8 cycles to every instruction, "just an average"; the 16 MHz V60 is rated at about
3.5 MIPS. The game profile now has `cpu_cycles_per_instruction`, applied to the per-line instruction
budget so interpreted and native runs match. VR uses 4.5 (1.78x); VF keeps 8 and runs exactly as before.

## VR's quick race restart

The solo host captures an in-memory simulation and gameplay snapshot at the start of the race-grid
countdown, rather than replaying recorded inputs. The snapshot includes V60 registers, RAM, display
lists, TGP and I/O state, timers and interrupts. It is retained through countdown phase `0x12`,
the brief `0x13` transition, and race phase `0x14`, then discarded outside those phases or in
linked play. Missing `0x13` originally caused the snapshot to be lost before the race began.

Restart restores the snapshot while retaining current rendering settings, resets the audio and
native CPU coroutine, and cuts interpolation so the old frame is not blended with the restored
countdown. The controller shortcut uses a one-second Back / View hold; a short tap and existing
Back-button combinations keep their usual behavior. Android's on-screen MENU uses the same virtual
gamepad button.

`make test-vr-local-host` checks state restoration and phase handling; `make test-vr-local-host-rom`
runs a scripted race with both interpreter and native CPU execution, including two restarts after
the `0x13` transition. `make test-host-gamepads` checks the hold timing and combination suppression.
These are nonvisual checks; the controller shortcut has not been tested on an Android device.

## VR's scene replay and long-race profiling

Replay is a VR-only host feature. The shared `game_host` exposes one optional
`replay_support` capability; other games do not implement replay methods. VR's host
owns recording policy, while `src/games/vr/replay.cpp` owns the
isolated viewer, playback clock, pause/seek/restart state, camera actions and
freeze/resume lifecycle. Both desktop host loops use that same session through
`src/host/replay_session.h`, retaining their own window, audio, input-edge detection
and picture scheduling. The VR session interprets replay input mappings from
`src/games/vr/replay_controls.h` and returns actions and sampled controls to the host.
The session implementation is linked only into
VR hosts and their tests, including the Android VR host.

The in-memory recording tracks the race-start time and difficulty, the selected
course, completed lap count, best lap and total race time when a player finishes.
The game's times use 1/32-second ticks: `501168` holds the finish time and
`501B80` holds consecutive lap times. Incomplete results are not recorded as a
finish. The recording also retains any cheats enabled during the race, including
changes made while instant replay is frozen. The qualifying and Grand Prix result
tests compare the game fields against actual scripted finishes and lap crossings.

Experimental scene encoding covers presentation and interpolation history, both
RAM regions, and mutable polygon, texture and character RAM. Its explicit
little-endian fields and paged memory use a versioned block container that shares
identical pages and page tables across scenes. Static polygon ROM is not copied.
The experimental race archive stores a single cabinet view per file, including
frame numbers, RAM hashes, analog inputs, timestamped sound commands and scene records. It rejects
unsupported simulation recordings and incompatible or corrupt files. The host
menus can manually save completed races in the game's `replays` data directory,
using atomic, collision-safe file helpers. Each saved replay has separate Play
and Delete actions on its list row; Left and Right select between them.
The same completed recording cannot be saved twice while its saved file exists;
deleting that file makes the recording saveable again.
During playback, Replay info shows the
recorded date (UTC), circuit, difficulty, total time, best lap, laps and cheat use.
An unfinished instant replay reports that race details are not yet available.
Archives from the earlier experimental
multi-view format are not supported.

The disk-staged recording prototype is opt-in via
`M1_EXPERIMENTAL_STAGED_REPLAY=1`. It uses a helper process and a bounded
shutdown wait, but helper startup can still block; interrupted publication may
have an uncertain result. It is not production-ready. The helper is included in
macOS and Linux packages; experimental staging is unavailable on Windows and
Android, where requesting it reports an error. Normal replay saving remains
available. Saved replays group compressed
scene pages to reduce disk usage. Progressive loading reads scene pages directly
from shared compressed groups without recompressing each page. The synchronized
group cache is bounded, and retained groups count against the scene-memory limit.
Older builds cannot read grouped archives. The
offline prototype can still be built and verified from an older ungrouped file:

```sh
python3 tools/replay_experiments/build_grouped_replay.py input.m1r grouped.m1r
python3 tools/replay_experiments/verify_grouped_replay.py input.m1r grouped.m1r
```

Disk encoding and loading use an isolated presentation-machine copy, leaving the
live cabinet untouched. Disk encoding traverses the in-memory scene graph directly: shared RAM chunks,
page tables and 3D packets are exported once and referenced by each scene.
Native presentation and 3D packets are converted to portable fields; shared 3D
packets are converted only once. Disk pages follow scene-section boundaries so
variable-length sections do not shift unrelated geometry out of alignment. Changed
pages use compressed XOR differences against shared full-page bases when smaller,
with periodically refreshed bases and no delta chains. Loading validates the portable
scene fields and retains their compressed pages directly, sharing their bases across
scenes instead of converting and recompressing each packet. Playback decodes those
portable fields on demand; live recordings continue using native scene packets.
Already-compressed page and RAM blocks are stored directly by the outer archive,
while other blocks are compressed when useful. Both kinds retain per-block and
archive checksums. The archive reader also accepts the prior all-compressed block
format; incompatible earlier scene formats are rejected. Size limits still apply.
Audio stores the command bytes delivered to the sound board and their exact scanlines,
plus per-frame music/effects volumes, rather than recorded PCM samples. Portable
sound-board checkpoints every 60 frames preserve the 68000, incoming UART state, sound chips,
music-voice routing and resampling history, including sounds already playing when
recording begins. Pending outgoing replies are omitted because replay audio has no
main CPU to receive them; this leaves the live sound board unchanged. Playback
restores these checkpoints on an isolated sound board and regenerates effects-only
stereo audio without running the main simulation CPU
or changing the live cabinet's sound. A bounded 60-frame sample cache supports
seeking and reverse playback; forward playback synthesizes frames only as needed.
Sound checkpoints are compressed and shared by the block archive. Earlier
PCM-based replay archives are intentionally unsupported.
Playback sessions can now start directly from a decoded recording, without
requiring live replay capture to be enabled. The replay library lists race
metadata, plays a selected recording in solo Virtua Racing, and offers a
separate confirmation before deleting a file. Each host save writes one view
per file; the multi-cabinet menu saves the primary cabinet's recording.
Reading the replay catalog and decoding a selected recording run in the background,
with loading status in the menu. The archive, manifest, audio and initial scene are
validated before playback starts; a background worker validates subsequent scenes,
prioritizing requested and upcoming scenes before resuming the remaining work.
Playback buffers when it reaches an unfinished scene, and a later scene error stops
playback with a message. Rewinding into already loaded scenes
remains available, and stopping playback cancels the remaining scene work. Leaving
the loading page prevents automatic playback; initial load failures are reported even
if the page is no longer open. The host waits for outstanding initial loads when it exits.
Replays > Save replay saves the completed race in the background; the menu reports completion or an error. Only one
save can run at a time, and quitting waits for it to finish. Native in-memory
packets are never the disk format.

General input replay and Model 1 scene capture, interpolation and renderer settings
remain shared mechanisms. Production viewing uses scene playback with unconditional
frame/RAM verification and no simulation CPU calls; verified simulation replay stays
available for the deterministic regressions. The ROM-backed local-host test also
exercises the session's pause, rewind, speed, restart, frame step, end and recording
resumption while checking unchanged live RAM.

During a solo race and its instant replay P, Start (including Android's touch
Start), and the menu controls open the same pause menu; Replay enters the
current recording, and Resume race exits it. P or Start exits completed and
multiplayer replays. A/Cross pauses replay playback,
while B/Circle has no dedicated replay action. Completed recordings are opened through
Replays > Watch last race and begin at the first recorded scene. The action is available only
when all local players have completed recordings; it keeps other players running
in multiplayer. Completed recordings survive game-setting restarts and manual resets;
only an unfinished recording is cleared after boot. The next race countdown replaces
the completed recording. The nonvisual regression
`build/bin/vr_local_host_test build/vr --replay-reset-retention` changes car color,
boots again, manually resets, plays the retained recording, and checks replacement
at the next countdown and cleanup of an unfinished recording.
Opening settings holds replay playback without changing its
play/pause state; closing settings restores that state without catching up elapsed
menu time. During a solo race, the pause menu offers Resume race, Replay when
the current recording is available, Settings, Restart race when supported, and
Quit race. Settings groups Display, Sound and Controls with a Back action; outside
a race these remain top-level entries. During instant replay, the menu offers only Resume race
and Back to replay; Resume race exits replay and restores the live race.
Settings, Restart race and Quit race remain in the live-game menu,
not the replay menu. Free camera is available during replay and operates
on the replay viewer; Live Monitor remains hidden. Replay sound commands regenerate
an effects-only stereo mix separately from live audio. Virtua Racing shares both
MultiPCMs between music and effects: its ROM command descriptors identify track
ownership, including voices reused for effects. Music voices are excluded before
mixing; reserved engine/tire voices and FM effects remain audible. Live volumes
are unchanged. VR supplies this routing policy to the shared sound board, while
games without replay routing do not maintain a separate effects mix. VR also
interprets the recorded analog channels for the shared replay HUD; those input
indicators are hidden when following a car whose inputs were not recorded.
Recorded replay sound plays
in either direction at every speed, with SDL adjusting its speed and pitch
from 0.25x to 4x. Rewind reverses regenerated stereo sample frames while preserving
the left and right channels; changing direction clears queued audio. Paused
playback remains muted.
Completed and multiplayer replay menus offer Back to replay, Exit replay and Quit.
Live Monitor remains hidden during replay, and race-disrupting choices remain
unavailable during a race.
Opening the menu during an unpaused, non-LAN attract sequence in Virtua Racing,
Star Wars Arcade or Wing War
instead leaves the simulation running with game inputs suppressed and audio
silenced until the menu closes. In this mode there is no dedicated close-menu
item; dismiss controls close it. This applies only when all local cabinets are in attract
mode when the menu opens; explicitly paused games stay paused.
Virtua Racing's attract detection uses the test dispatcher's `0x40df00` flag to exclude
the service menu: the mode byte also takes the test-menu value during normal attract.
F8 and the controller Share button are not replay shortcuts.
Page Up and Page Down have no dedicated replay action; timeline seeking, Home
restart and paused frame stepping remain available.
Linked recordings recognize the arcade car anchor submitted from FEAD29 as well
as the standalone driver anchor from FEFB46; the linked anchor is not a rear-view
pivot. Without it, the linked countdown never became ready for recording.

Replay presentation now records renderable scenes instead of reconstructing the
simulation for each seek. Scenes retain display lists, dynamic geometry, materials,
lights, tiles and interpolation history. Unchanged 4 KiB memory pages and compressed
archive chunks of up to 16 KiB are shared across the recording. Each frame references its
own retained data, without a chain of deltas. Normal recording retains frame
numbers, RAM hashes, sound commands and sound-board checkpoints, but not simulation
inputs, link events or simulation checkpoints.
Scene viewing checks captured frame/RAM integrity; it does not re-execute the
simulation. Tests and diagnostics can set `host_context::race_replay_verify_simulation`
to retain the additional data and bounded checkpoints needed for verified
deterministic simulation replay.

The next check was whether background capture and retained storage could sustain
a long race. `tests/games/vr/local_host_test.cpp` has a native profiling mode:

```sh
make build/bin/vr_local_host_test
build/bin/vr_local_host_test build/vr --profile-replay off 18000 qualifying
build/bin/vr_local_host_test build/vr --profile-replay inputs 18000 qualifying
build/bin/vr_local_host_test build/vr --profile-replay scenes 18000 qualifying
build/bin/vr_local_host_test build/vr --profile-replay scenes-only 18000 qualifying
```

`scenes` retains simulation data for comparison with the historical profiles below;
`scenes-only` matches production recording. Repeat with `off-drawn`, `inputs-drawn`,
`scenes-drawn` and `scenes-only-drawn` to include CPU 1x smooth
rendering, with ray tracing disabled. Run workloads sequentially, not concurrently,
to avoid CPU contention. The default scenario is `views` in PC mode; `qualifying`
uses the existing automatic driver with arcade rules. The harness starts at race
phase `0x14`, applies ordinary scripted inputs and leaves the race timer intact.

These are unpaced processing benchmarks, not desktop FPS, GPU, ray-tracing or
visual-correctness checks. 18,000 machine frames represent 312.912 seconds at
`16000000 / (656 * 424)` Hz, with a 17.384 ms frame budget. The harness deliberately
continues through results, menus and attract mode after the race finishes.
`racing_frames` and `first_results` distinguish real racing from that continuous
session stress workload.

JSON Lines output records memory every 600 frames, frame-work mean/p50/p95/p99/
maximum and budget exceedances, and separate simulation, recording, rendering and
checkpoint times. A cumulative RAM digest is computed outside measured frame work
for comparison at matching sample positions. Memory accounting separates retained
scenes, estimated checkpoint payload and input allocations from process RSS and
peak RSS. macOS also reports physical footprint and compressed memory; those two
fields are `null` on Linux. Scene accounting excludes checkpoints, temporary
compression buffers and allocator overhead, so its limit is not a process-memory
limit.

On the same machine, sequential 3,000-frame qualifying runs measured the previous
combined recording against scene-only recording, before the camera-sharing change
described below. The RAM digest was identical
(`4eabfa4dd520a987`), and scene playback used zero simulation CPU calls.
Estimated retained scene/checkpoint/frame allocations fell from 293.782 MiB
(121.444 + 171.900 + 0.438) to 121.602 MiB (121.446 + 0 + 0.156),
approximately 172.180 MiB or 58.6%. Process RSS at the end of recording fell
from 875.672 to 685.391 MiB; RSS also includes non-recording allocations and
allocator effects. Mean recording work was 2.803 versus 2.822 ms/frame in these
individual runs, so this measurement does not establish a speed improvement.
The frame-allocation figure includes the frame vector even in scene-only mode.

Spectator camera rigs originally occurred in both presentation-list metadata and
logical 3D history. Giving each rig vector its own compression section aligned its chunks
with the existing logical-history camera section, allowing the same exact bytes
to share storage. The serialized data and independent scene loading are unchanged.
In sequential 3,000-frame qualifying runs, scene-only retention fell from
121.445 to 95.100 MiB (21.7%); the RAM digest remained `4eabfa4dd520a987`,
and 129 direct seeks and all 3,000 reverse loads used zero simulation CPU calls.
Recording times in individual runs varied, so they do not establish a speed change.

VR scene capture now retains the camera inputs at each display-list write instead
of serializing those computed rigs. Playback reconstructs each list's rigs from
those inputs and the installed ROMs, including older lists used for interpolation.
This keeps list-time car state, trackside cuts and sky inputs distinct from the
later frame's RAM. The scene still retains mutable graphics data and display
lists; car types and positions alone cannot reproduce those rendering commands.

### Baseline capture costs and memory limit

The first profiling pass, before the record-sharing changes below, used six
sequential runs on Apple M5 Max / macOS 27.0.1:

| Mode | Completed frames | Mean work | p95 work | p99 work | Maximum work |
| --- | --- | --- | --- | --- | --- |
| Off, headless | 18,000 | 0.809 ms | 1.086 ms | 1.244 ms | 2.139 ms |
| Inputs, headless | 18,000 | 1.127 ms | 1.418 ms | 1.561 ms | 2.533 ms |
| Scenes, headless | 11,776 | 4.302 ms | 4.728 ms | 5.006 ms | 13.128 ms |
| Off, CPU-rendered | 18,000 | 2.603 ms | 3.202 ms | 3.460 ms | 4.698 ms |
| Inputs, CPU-rendered | 18,000 | 2.919 ms | 3.526 ms | 3.789 ms | 4.935 ms |
| Scenes, CPU-rendered | 11,762 | 6.213 ms | 6.830 ms | 7.232 ms | 12.372 ms |

No measured frame work exceeded the 17.384 ms budget in these runs. The separately
timed recording stage averaged 3.330 ms/frame headless and 3.402 ms/frame with
rendering, versus 0.312/0.314 ms for inputs and hashes alone. Checkpoint capture
occasionally spiked: its headless scene-run maximum was 7.013 ms, versus 1.470 ms
in the CPU-rendered scene run. Means cover different completed intervals because
scene recording stops earlier; subtracting whole-run means is not a
matched-duration overhead estimate.

The four off/input controls completed 18,000 frames, including 13,307 racing frames
(about 231 seconds), with first results at frame 13,702 (about 238 seconds).
**Both scene runs hit the 512 MiB scene cap before that race finished.** Their
successful prefixes lasted 204.714 and 204.471 seconds, retaining 511.948 and
511.969 MiB of accounted scene data. Scene growth averaged about 145 MiB per
simulated minute. Earlier runs reached the cap closer to 210 seconds; compressed
sharing and storage totals vary slightly between runs, so this is not a guaranteed
maximum recording duration.

Bounded checkpoints retained an estimated 171.538 MiB, separately from the scene
cap; input allocations at the cap were 1.750 MiB. Recording-process physical
footprint was 1321.751 MiB headless and 1327.892 MiB with CPU rendering, about
1.3 GiB. RSS can drop when macOS compresses pages without reducing retained scene
data, which is why footprint and compressed-memory counters accompany RSS.

The cap returns `replay scene recording memory limit reached`. The profiling CLI
returns 3 for this expected limit, 0 on completion, 1 on other failures, and 2 for
invalid profiling arguments. `completed_frames`, end-sample memory and digest
describe the successful prefix; `attempted_frames` and timing samples also include
the failed capture attempt. The game host discards failed recordings rather than
silently evicting scenes or falling back to reconstruction. The diagnostic harness
retains the prefix only long enough to benchmark its playback.

### Direct seeking, rewind and verification

Each scene run loaded 129 targets across its retained history, then traversed every
successful frame in reverse. The presentation machine's simulation CPU callback
was counted and had to remain unused; the scene player checked captured frame
numbers and RAM hashes on every load. These timings exclude rendering:

| Recorded prefix | Direct seek mean / p95 / max | Reverse mean / p95 / max | Simulation CPU calls |
| --- | --- | --- | --- |
| 11,776 frames | 1.332 / 1.540 / 1.729 ms | 1.243 / 1.458 / 2.566 ms | 0 |
| 11,762 frames | 1.293 / 1.531 / 1.786 ms | 1.230 / 1.442 / 2.005 ms | 0 |

Opening the diagnostic presentation machine raised process physical footprint to
1546.205 and 1555.424 MiB, about 1.5 GiB. All six modes had identical cumulative
RAM digests at 19 common sample positions through frame 11,400; all four complete
control runs also had identical final digests. This checks that capture and
rendering did not perturb the scripted simulation, not that scene viewing performs
deterministic re-execution.

The native ROM-backed replay regressions also passed: complete-race retention,
direct scene access, camera overrides, unchanged live state, corrupted-hash
rejection, checkpoint seeking and linked peer retirement. CLI checks covered the
default scenario, drawn mode, single-frame playback and explicit invalid-argument
failures. The actual game executable was built and matched `vr-native`.

This established retained scene growth, not reconstruction or seek latency, as the
immediate bottleneck.

### Sharing stable scene records independently

The initial archive compressed one continuous byte stream at fixed 16 KiB offsets.
Variable-length visibility and object records shifted later chunk boundaries.
Unchanged geometry and older display lists could therefore get new compressed
representations merely because preceding state grew. Raw `render_object` and
visibility copies also included padding and unused optional storage.

Capture diagnostics now report allocations by semantic section on two adjacent
frames every 300 machine frames (`M1_LOG_REPLAY_SCENES=1`). Sampling only every
300th frame had hidden the more expensive new-list phase: adjacent baseline
captures retained about 16 KiB versus 61-79 KiB. The new-list phase allocated
substantial list-metadata and slot data, not just changing RAM.

The archive now starts chunks independently at RAM, material, display-list,
visibility, camera and geometry sections. Each interpolation slot's polygon and
object descriptors are kept separately from its changing matrix, lighting and
visibility state. Historical lists and stable slot records can reuse the same
compressed chunks regardless of their position in the frame archive. Object and
visibility fields are serialized explicitly; optional values store a presence flag
and only their active payload. Each chunk records its own uncompressed length.
The existing CRC-indexed pool still confirms exact compressed-byte equality and
length before sharing, so hash collisions do not alter retained data.

Frames remain independently accessible. Loading concatenates that frame's direct
chunk references and restores the same render state, without replaying another
frame or following deltas. Polygon, texture and character-page sharing, input/hash
recording, verification checkpoints and the 512 MiB scene cap are unchanged.

The same sequential 18,000-frame qualifying workload was repeated with drawing
disabled and with CPU 1x smooth rendering / ray tracing off:

| Mode | Completed frames | Retained scenes | Mean / p95 / p99 work | Recording mean |
| --- | --- | --- | --- | --- |
| Scenes, headless | 18,000 | 454.959 MiB | 4.313 / 4.864 / 5.268 ms | 3.403 ms |
| Scenes, CPU-rendered | 18,000 | 456.540 MiB | 6.231 / 7.001 / 7.415 ms | 3.528 ms |

**Both runs now complete the real race and all 312.912 seconds of the continuous
session without hitting the unchanged cap.** Race duration and first-results
frame remain identical to the controls. At matching frame 11,400, retained scenes
fell from 495.956 to 296.011 MiB headless (40.32% less), and from 496.539 to
297.005 MiB with CPU rendering (40.18% less). Whole-session retained growth averaged
83.75-84.05 MiB per simulated minute, down from about 145 MiB/min in the baseline.
These whole-session rates include results/menus and are not a promise for every
course or longer race.

No frame work exceeded the 17.384 ms budget. Maximum work was 7.708 ms headless
and 10.557 ms with CPU rendering. More independently compressed records slightly
increase recording-stage costs compared with the baseline; whole-run means still
cover different intervals and are not matched-duration overhead estimates.
Checkpoint payload remained 171.538 MiB, with 3.500 MiB of input allocations at
18,000 frames. Recording footprint was 1242.361/1251.517 MiB despite retaining
more history than the capped baseline. Opening the diagnostic presentation machine
raised footprint to 1447.502/1457.798 MiB. macOS compressed some pages during the
headless run, so RSS alone would overstate the memory improvement.

Both complete recordings passed all 30 cumulative RAM samples through frame
18,000 against the original off/input controls, including the identical final
digest. All 18,000 frames were then traversed in reverse with captured frame/RAM
checks and zero simulation CPU calls:

| Recording | Direct seek mean / p95 / max | Reverse mean / p95 / max |
| --- | --- | --- |
| Headless capture | 1.265 / 1.465 / 1.652 ms | 1.196 / 1.411 / 1.905 ms |
| CPU-rendered capture | 1.259 / 1.465 / 1.583 ms | 1.197 / 1.416 / 1.939 ms |

Playback timings exclude rendering. The focused nonvisual scene regression also
changes every slot's transform and grows one geometry record ahead of other stable
records, requiring less than 16 KiB of new accounted storage. Loading the old and
new scenes out of order checks polygon/material descriptors, active and absent
optional transforms/bounds/lights, visibility and independent renderer settings.
This validates sharing and state restoration, not rendered appearance. The
memory cap still bounds longer recordings; this change does not add Live Monitor
cameras, followed-car selection or uncaptured geometry.

An extended 30,000-frame target confirmed that the limit still fails explicitly:
the optimized recording retained 19,944 frames (346.706 seconds), then stopped on
attempt 19,945 at 511.969 MiB with exit status 3. The completed race remained within
that prefix; the diagnostic rewind checked every retained frame with zero CPU
calls. This is a measured continuous-session limit, not a new guaranteed race
duration.

Native and interpreter ROM-backed replay regressions passed again, including
camera overrides, checkpoint seeking, corrupted-hash rejection and linked peer
retirement. The game executable was rebuilt and matched `vr-native`. Four replay
camera views and a CPU ray-traced view were manually inspected for car geometry,
materials and HUD presentation; no automated screenshot or rendered-pixel
comparisons were used. The temporary inspection pictures were removed.

### Recording timestamped 3D updates separately from machine ticks

The game's 3D display lists generally update on alternating machine ticks, near
30 Hz, while the emulated board runs at about 57.52 Hz. Previously each tick
archived all three logical 3D histories again, even when interpolation was still
using the same source states. Shared compressed chunks avoided much duplicated
payload, but repeated chunk-reference arrays and compression work remained.
Intermediate ticks are not simply interpolated pictures: CPU, I/O and audio still
execute, and RAM, tiles, sky and display-list staging can change independently.

Each tick now retains a presentation packet and direct references to three
immutable, timestamped 3D-history packets. Unchanged histories reuse the existing
packets instead of recompressing them or allocating their reference arrays again.
A bounded cache holds the last three serialized logical states and weak packet
references. Reuse requires exact serialized-byte equality, not just a matching
display-list hash, timestamp or fixed every-other-tick schedule. Lighting,
visibility or geometry changes at the same timestamp therefore still produce a
new record; empty histories and cuts are retained too. The cache's raw-byte
high-water capacity is charged to scene accounting.

The per-tick presentation packet deliberately keeps full renderer-callback RAM,
display-list buffers and staging/metadata, materials, tiles and sky state.
Polygon, texture and character pages are still checked each tick. This preserves
arbitrary renderer callbacks, non-smooth display-list compatibility and the
existing full captured-RAM checks; it is not a HUD-only packet. Inputs, sound/link
events and RAM hashes remain recorded at every executed machine tick, and
deterministic replay checkpoints are unchanged. Loading restores the tick packet
and its three directly referenced histories, without traversing previous ticks.
Source timestamps remain available to the existing interpolation and camera-cut
logic, including during reverse playback.

Repeating the same sequential 18,000-frame qualifying workload produced:

| Mode | 3D records / machine ticks | Retained scenes | Mean / p95 / p99 work | Recording mean / p95 |
| --- | --- | --- | --- | --- |
| Scenes, headless | 8,841 / 18,000 | 394.434 MiB | 3.362 / 4.030 / 4.263 ms | 2.447 / 2.903 ms |
| Scenes, CPU-rendered | 8,841 / 18,000 | 396.015 MiB | 5.209 / 6.063 / 6.387 ms | 2.546 / 2.973 ms |

`scene_3d_records` in profiling memory rows counts newly retained immutable
logical-history packets, including the initial empty state; it does not count
rendered pictures or tick wrappers. Both runs still retained all 18,000 ticks,
including 13,307 racing ticks and first results at tick 13,702. The lower
whole-session 3D-update rate also includes results, menus and attract mode.

Compared with the stable-record-sharing pass above, retained scene storage fell
another 13.30% headless and 13.26% with CPU rendering. Mean recording-stage work
fell 28.09% and 27.83% over the same completed interval. Storage did not halve:
the per-tick presentation dependencies intentionally remain, and compressed
payload sharing had already removed much duplication. Neither run exceeded the
17.384 ms work budget; maximum work was 11.119/10.034 ms. Checkpoint payload and
input allocations stayed at 171.538 and 3.500 MiB respectively.

Recording-process physical footprint was 1185.423/1193.267 MiB, rising to
1386.548/1394.345 MiB with the diagnostic presentation machine. Headless recording
RSS was only 640.984 MiB while macOS reported 551.313 MiB compressed, illustrating
again why RSS alone does not describe retained storage.

All 30 cumulative RAM samples matched all four original off/input controls, with
the same final digest `c47567e569a31190`. Each recording passed 129 direct seeks
and all 18,000 reverse loads with captured frame/RAM validation and zero
simulation CPU calls:

| Recording | Direct seek mean / p95 / max | Reverse mean / p95 / max |
| --- | --- | --- |
| Headless capture | 1.243 / 1.461 / 1.528 ms | 1.187 / 1.406 / 1.780 ms |
| CPU-rendered capture | 1.266 / 1.530 / 1.865 ms | 1.193 / 1.411 / 2.650 ms |

These playback timings exclude rendering. An extended 30,000-tick target stopped
explicitly with exit status 3 on attempt 23,168, retaining 23,167 ticks
(402.735 seconds), 11,425 logical records and 511.986 MiB of scenes. That is
16.16% more continuous-session duration than the preceding sharing pass, with the
same 512 MiB cap, not a guaranteed maximum race length. The successful prefix
matched all 30 control samples through tick 18,000; every retained tick passed
reverse-load checks with zero CPU calls (1.193 ms mean, 1.408 ms p95).

Focused nonvisual tests cover held 3D histories with independently changing
tick/RAM/tile/sky state, irregular update timing, same-timestamp lighting changes,
empty histories and out-of-order restoration. Native and interpreter ROM-backed
replay regressions passed, including camera overrides, unchanged live state,
corrupted-hash rejection, checkpoint seeking and linked peer retirement. Current
ray-tracing-setting checks passed, and the actual game executable was rebuilt
and matched `vr-native`. Four replay camera views and a CPU ray-traced view were
manually inspected; no automated screenshot or rendered-pixel comparisons were
used. Temporary inspection pictures were removed. This storage change does not
add Live Monitor cameras, followed-car selection or uncaptured geometry.

### Sharing the remaining per-tick RAM presentation data

The next pass measured every accounted allocation, rather than extrapolating from
the two adjacent diagnostic samples. `M1_LOG_REPLAY_SCENES=all` emits section
allocations for every capture; other values retain the adjacent-frame sampling.
Diagnostics distinguish presentation and 3D chunks and include packet-reference
capacity, wrappers, asset pages and raw-cache growth. Summing all section rows
matched the total scene accounting exactly across the initial capture and all
18,000 ticks:

```sh
M1_LOG_REPLAY_SCENES=all build/bin/vr_local_host_test build/vr \
  --profile-replay scenes 18000 qualifying > profile.jsonl 2> sections.log
```

Diagnostic runs are for retention attribution, not clean capture timing: logging
and section-map bookkeeping add work. Separate runs with diagnostics disabled
provide the performance figures below. All workloads ran sequentially.

RAM was the largest retained section: 128.698 MiB of the 394.434 MiB recording.
It contributed 101.014 MiB during the 13,701 ticks before first results and
27.676 MiB during the remaining 4,299 ticks. The pre-results interval also includes
non-racing transitions; the harness still counted 13,307 actual racing ticks.
Raw RAM had already been compressed in 16 KiB chunks, but sparse writes could
require a new compressed representation of the whole chunk.

NV RAM and work RAM now have independent packets of compressed 4 KiB pages.
Exact comparisons against one cached raw copy per RAM buffer reuse unchanged
pages without recompressing them; a wholly unchanged buffer reuses its packet.
Changed pages use the existing CRC-indexed compressed pool with exact byte/length
confirmation. Each tick's packet references all its pages directly, without a
delta chain. The two raw caches add 320 KiB to charged cache capacity, not 320 KiB
per tick. Loading checks the RAM sizes and restores every byte before renderer
callbacks and captured-RAM verification. This does not omit RAM, skip ticks,
weaken hashes or change simulation/checkpoint behavior.

A full-run 8 KiB-page alternative retained 372.267 MiB, versus 371.601 MiB with
4 KiB pages, so the smaller measured option was kept. Finer pages add compressed
record and reference overhead; the gain is not the size of all unchanged RAM.
The 4 KiB pass also shortened the remaining presentation packet enough to halve
its reference-vector capacity:

| Accounted section, complete 18,000-tick recording | Before | After |
| --- | --- | --- |
| RAM chunks / independent RAM packets, including their references | 128.698 MiB | 120.592 MiB |
| Remaining presentation packet references | 35.158 MiB | 17.579 MiB |
| Presentation display lists | 51.937 MiB | 51.937 MiB |
| Presentation list geometry | 32.637 MiB | 32.637 MiB |
| Presentation tiles | 13.339 MiB | 13.339 MiB |
| Total scenes, including wrappers, caches and other sections | 394.434 MiB | 371.601 MiB |

RAM retention fell to 94.472 MiB before first results and 26.108 MiB afterward,
excluding the initial capture. The remaining sections were not removed or
resampled to obtain the saving.

Final runs without allocation diagnostics used the same 312.912-second qualifying
workload and retained all 18,000 ticks and 8,841 3D records:

| Mode | Scenes | Mean / p95 / p99 work | Recording mean / p95 | Over-budget work samples / maximum |
| --- | --- | --- | --- | --- |
| Headless | 371.601 MiB | 2.889 / 3.418 / 3.664 ms | 2.073 / 2.426 ms | 0 / 6.895 ms |
| CPU 1x smooth, ray tracing off | 373.183 MiB | 4.752 / 5.561 / 6.029 ms | 2.248 / 2.628 ms | 1 / 25.001 ms |

Scene storage fell another 5.79%/5.77% from the timestamped-3D pass. Recording
footprint was 1155.126/1165.001 MiB, rising to 1359.689/1369.798 MiB during
diagnostic playback. Checkpoints and input allocations remained 171.538 and
3.500 MiB. These are separate unpaced processing runs, not guaranteed desktop
frame times; the CPU-rendered run did have one sample above the 17.384 ms budget.

Both runs matched all 30 cumulative RAM samples against all four original
off/input controls and the final digest `c47567e569a31190`. Each passed 129 direct
seeks and all 18,000 reverse loads with frame/RAM checks and zero CPU calls:

| Recording | Direct seek mean / p95 / max | Reverse mean / p95 / max |
| --- | --- | --- |
| Headless | 1.213 / 1.292 / 1.350 ms | 1.182 / 1.279 / 2.334 ms |
| CPU-rendered | 1.238 / 1.320 / 1.360 ms | 1.195 / 1.278 / 3.417 ms |

Playback timings exclude rendering. The extended 30,000-tick target retained
24,767 ticks (430.550 seconds), then failed explicitly on attempt 24,768 at
511.999 MiB with exit status 3. This is 6.91% longer than the preceding pass with
the same 512 MiB cap, not a guaranteed maximum race duration. All common RAM
samples matched the preceding cap run; all 24,767 retained ticks passed reverse
checks with zero CPU calls (1.192 ms mean / 1.296 ms p95). This run had one
over-budget work sample, with a 21.124 ms maximum.

The focused nonvisual regression changes one byte in incompressible RAM and
requires less than 12 KiB of new storage, then changes bytes across a page boundary
and at both RAM buffers' endpoints. Loading old and new scenes out of order checks
the entire NV/work RAM contents. Native and interpreter ROM-backed replay
regressions and current ray-tracing-setting checks passed; the rebuilt game
executable matched `vr-native`. Four camera views and a CPU ray-traced view were
manually inspected for car geometry, materials and HUD state. No automated
screenshot or rendered-pixel comparisons were used, and all temporary inspection
pictures were removed.

### Deduplicating replay asset pages

Polygon, texture and character RAM still retain every byte in immutable 4 KiB
pages. A per-recording CRC32-indexed pool shares identical pages across positions,
asset types and captures; a full byte comparison confirms every match, including
hash collisions. Unchanged pages at the same position bypass hashing as before.
Scene page tables retain direct references, so restoration needs neither a delta
chain nor decompression. The pool uses weak references and is released with the
recording. Accounting charges new pages and pool entries using the same overhead
estimate as the existing compressed-chunk pool, in addition to page-table storage.

On the same unpaced 3,000-tick headless qualifying workload, accounted initial
scene storage fell from 18.517 to 1.782 MiB and final storage from 95.101 to
78.366 MiB, a 16.735 MiB (17.6%) saving. This is a fixed initial saving for this
workload, not a projected per-tick saving. The final RAM digest remained
`4eabfa4dd520a987`; 129 direct seeks and all 3,000 reverse loads passed with zero
simulation CPU calls. Capture mean/p95 was 2.890/3.417 ms before and
2.790/3.247 ms after; individual runs are not a performance guarantee. The
focused nonvisual test covers duplicate pages across types and captures,
deliberate CRC32 collisions and out-of-order restoration. Visual appearance was
not manually checked for this storage change.

### Bounded RAM-page deltas

NV and work RAM pages can now store a compressed XOR against a full compressed
page, instead of compressing every changed page independently. Each delta refers
directly to its full page, never to another delta; after at most 32 changed
versions of a page its next change establishes a new full reference. A full
page is also chosen whenever its compressed representation is no larger than
the delta. Unchanged pages and identical compressed chunks remain shared.
Capture keeps raw reference pages and their metadata in a bounded cache, whose
capacity is charged to scene storage. Random access needs at most two
decompressions per changed page and does not run the simulation or weaken the
frame and RAM verification.

For the same 3,000-tick headless qualifying profile, accounted scene storage
fell from 78.364 to 72.240 MiB (7.8%); initial storage grew from 1.782 to
2.100 MiB for the reference cache. Diagnostic section totals for RAM packets
and chunks fell from 20.403 to 13.963 MiB, excluding the separately accounted
raw cache. The final RAM digest remained `4eabfa4dd520a987`; 129 direct seeks
and all 3,000 reverse loads passed with zero CPU calls. Recording mean/p95 was
2.624/3.059 ms before and 2.719/3.152 ms after; direct-seek mean/p95 was
1.244/1.464 ms and 1.225/1.295 ms, respectively. These individual unpaced runs
are measurements, not guaranteed frame times.

The focused nonvisual test checks full NV/work RAM contents through sparse
changes, reference rollover, compressible replacements, page boundaries and
out-of-order seeks. Visual appearance was not manually checked.

### Sharing camera and geometry records

Camera-rig and geometry sections retain their existing 16 KiB maximum chunks,
but their uncompressed contents now have a per-recording CRC index. A candidate
is decompressed and compared byte-for-byte before sharing, including across
presentation and 3D sections. Changed presentation chunks can instead store a
compressed XOR against an immutable full reference. References never point to
other deltas, and a reference is refreshed after at most 32 newly encoded deltas;
a full chunk is used when it compresses no larger. The reference cache, index,
shared objects and chunk references are included in scene accounting.

On the same 3,000-tick headless qualifying profile, total scene storage fell
from 72.240 to 69.433 MiB (3.9%). Diagnostic presentation camera allocations
fell from 13.340 to 12.005 MiB and presentation geometry from 7.286 to 4.825 MiB;
other allocation and cache overhead offsets part of these savings. The final RAM
digest remained `4eabfa4dd520a987`; 129 direct seeks and all 3,000 reverse loads
passed with zero CPU calls. In separate unpaced runs, recording mean/p95 was
2.883/3.448 ms before and 2.486/3.013 ms after, while direct-seek mean/p95 was
1.261/1.365 ms before and 1.442/1.591 ms after. Deltas may require an extra
decompression, and these individual timings are not guaranteed frame times.

Splitting each camera rig into its own compressed chunk increased retention to
80.357 MiB, and splitting presentation geometry into 4 KiB chunks increased it
to 73.989 MiB, so those alternatives were not retained. Focused nonvisual
tests change camera and geometry records across reference refreshes, compare
out-of-order restorations and check a meaningful allocation bound. Visual
appearance was not manually checked.

### Compact replay chunk references

Presentation and 3D packets now store 32-bit chunk indices instead of shared
pointers for each chunk. A per-recording segmented table owns the referenced
chunks and counts packet references; empty blocks are reclaimed when their
last reference is released. Packet lifetimes keep the table alive, so retained
scenes still restore directly and independently of the source machine. Indices
are not reused; exhausting the 2^28 index space reports a recording error.
Table and reference-vector allocations are included in scene accounting.
RAM-page references are unchanged.

On the same 3,000-tick headless qualifying workload, accounted scene storage
fell from 69.437 to 66.759 MiB (3.9%). The final RAM digest remained
`4eabfa4dd520a987`; 129 direct seeks and all 3,000 reverse loads passed with
zero simulation CPU calls. In separate unpaced runs, recording mean/p95 was
2.496/3.198 ms before and 2.510/3.162 ms after; direct-seek mean/p95 was
1.419/1.663 ms before and 1.388/1.467 ms after. These individual measurements
are not guaranteed frame times. The focused nonvisual test checks retained
scenes after source-machine destruction and release of other scenes, with
out-of-order loads. Visual appearance was not manually checked.

### Presentation-only spectator replay prototype

Replay now supports Live Monitor-style followed-car selection without starting
another linked emulated machine. It supports the four player-car camera presets,
the native helicopter framing and the course-specific trackside camera tables.
The automatic broadcast director, group framing and portrait/commentary are not
run. The added cameras need renderer metadata, not more geometry
capture or a storage-limit increase.

With Full draw distance, the existing scenery callback retains the static track
and supplements distant cars with models positioned from their saved poses.
At recorded tick 900, native and interpreter ROM-backed checks found 16 captured
targets for 16 active cars. This is sampled coverage, not a guarantee for all
scenes or draw-distance settings. With LOD Off, supplemented cars use the same
full-detail shadow, body and wheels as visible ones; with LOD On or Arcade
distance, Arcade-model rivals can still be a coarse one-piece model. Player-model
substitution uses a detailed body and wheels, but scenery coverage still depends
on the captured scene.

Target discovery excludes screen-space and above-HUD objects and matches each
active car's body or distant-model descriptor, including retained rigs whose
bodies were culled. Camera anchors use the submitted
body transform or compose a distant extra's transform with its parent, using the
same composition helper as rendering. Smooth replay interpolates those anchors.
A rival can pass between the arcade's car pass and the supplement from one list to the
next. Interpolation then pairs the two representations: a game-drawn part starts from
its older supplemented pose, also when the camera follows that car, and a supplemented
copy starts from the older game-drawn part, taken into its parent's older frame. A wheel
whose model changed keeps its place relative to a paired body part. Without that pairing,
the car jumped about two game frames ahead, and the world around a followed car jumped
with it. `build/bin/vr_local_host_test` checks that the followed rival's world path stays
continuous across those switches.
Car selection is a presentation-only owner override: it does not alter inputs,
RAM, recorded events or the simulation verification path, and scene playback
continues to execute zero simulation CPU calls.

Replay camera framing follows the native FF15C6 table and FEF129/FEF755 camera
math, rather than treating those view-space translations as an eye position.
Each display-list history captures the active cars' model-to-view matrices for
all six views and their look-back variants. These include the recorded heading,
track pitch/roll, suspension pose and ride height. External and cockpit heading
rules remain distinct. All native views anchor to the body/nose, not the separate
driver mesh, whose origin and orientation can differ.

The helicopter uses FEE66B's top-down framing and default 32-unit offset,
applied before the followed car's track pitch/roll/heading as in FEF755/FEF8C1.
Trackside reads the three FD59AD course tables: 19 world-space camera
positions with inclusive road-section bounds, selected using the followed car's
+A6 section. FEE6DE supplies the distance-dependent 0.09 zoom, 0.1–20 clamp and
distance/30 eye-height correction capped at 5. Outside those sections it uses
helicopter framing, as the native monitor does. Replay stores the native 70-unit
projection (including the cabinet's wide-monitor correction) with each rig.
The renderer applies it only to world geometry, updating normal projection and
clipping through the existing zoom path. A changed trackside entry is a camera
cut, not an interpolation between distant camera positions.
Smooth replay also captures each view's world-to-view rotation separately from the
car's pose. It interpolates that rotation with a quaternion and composes it with
the inverse of the still world's interpolated camera rotation. Interpolating the
combined model-to-view matrices instead introduced shear between recorded frames,
deforming nearby static scenery such as the bridge. Camera cuts and unblended
arcade frames retain their existing behavior. The nonvisual `--replay-scenes`
regression checks independent car/camera turns at five fractions, including both
endpoints, and requires a rigid world transform with unchanged RAM. Visual
confirmation of the bridge's appearance remains a manual check.
Ray-traced replay lighting uses that same interpolated world-camera frame.
Previously the light direction came from the newer recorded camera while the
bridge and road were between cameras, so their shadows shifted between recorded
frames even with rigid scenery transforms. The renderer now transports the
recorded light into the camera frame actually used by the shadow casters before
applying the replay-view and viewport rotations. This also covers carried older
lists at skipped updates or cuts. CPU and GPU shadow batches share this light
calculation; recordings, simulation and polygon shading are unchanged. The
nonvisual regression requires the shadow ray to hit a fixed overhead bridge
surface at the same distance at all five interpolation fractions, checks carried
older lists and verifies the GPU batch uses the same ray direction. ROM-backed
native and interpreter tests also require stable light relative to static scenery
over eight bridge-camera pairs following four rivals, with zero simulation CPU
calls and unchanged RAM. These checks do not replace manual visual confirmation.
Broadcast skies use FEF230/FEF325's pitch offset and FEF380's -256 sine scale,
rather than the four player views' sky rule.
The replay draws the monitor's caption. FF0605 stores the caption index at
501A47 as course × 7 plus the matched entry counted from the end of the course
table; FF5634 prints the 13-character string addressed by FD5AEC at that index.
Index 0 is HELICOPTER. Replay derives the index from the rig's captured trackside
entry, reading only ROM and the course byte, so the caption needs no CPU call.
FF8926 writes each character c as the map entry (c × 2 + (83 << 7) − 40) | 8000
at tile address 700588 (row 11, column 4), with entry + 1 in the row below: an
8×16 font. "FROM" sits at row 9, column 7 in the 8×8 font. The
player cabinet holds the same font tiles and palette line as the monitor, so the
replay builds these entries itself and draws them with the machine's own tiles,
as a presentation-only image in the top layer's place, pinned to the left edge in
widescreen like the monitor's HUD. Nothing is
written to tile RAM. The replay label then names only the view (Helicopter or
Trackside).
Replay overlay groups use the output screen's edge offsets independently of the
recorded game's HUD phase and narrow/wide state. Previously the live HUD's
phase-dependent pinning gate could move both the caption and car panel back into
the central 4:3 area during replay. Live HUD gating remains unchanged. The
nonvisual replay-scene regression requires the overlay layout cache to remain
stable across those recorded-state changes at 4:3, 16:9 and 21:9.
A 21:9 Car 9 fixture in a phase where live HUD pinning is disabled was manually
inspected with the caption at the left edge and the car panel at the right.
The monitor's car panel is added the same way. FF54C0 redraws it every frame
from its followed car's record (5E of the camera at 501378). The color name is
FD49A1[B6], a ROM tile image at row 31, column 44, over a blank 12×3 field. FF8F88
draws the car number B6 + 1, LAP and SPEED (record field 14) as right-aligned
2×3-tile digits 8460 + 6d, with blanks at 8400. The lap is the signed lap byte 70
(AI cars hold −1 until they cross the line), plus one until it reaches the
race's lap count at 5011A4. RANK is
1B0 with FD42B1's ST/ND/RD/TH image, shown only when 40D826 counts more than one
linked racer. The static labels use FF8926's font in color 3, and km/h is FF870D's
characters 83 and 84. Replay follows the selected car rather than the monitor's
director. Human drivers get the full panel, and AI cars, which have no color name or
number, get lap and speed only. In standalone play with the color option, the
player's name follows the 40DCA2 livery the car is drawn with. Each overlay group is
pinned to its own edge, so the caption moves left and the panel moves right in
widescreen. Nothing writes FF55E0's monotonic lap field 1B5 (the replay reads the
lap byte directly).
During multiplayer replay, the monitor's bottom-left position list is also drawn
in all replay views. It sorts the recorded human car records by their linked-racer
rank and uses the original position and color-name tiles. It is omitted for solo
play and while the recorded racer records are incomplete; it reads captured RAM
without running the simulation or changing the recording.
This is deterministic per-car camera selection, not a reconstruction of the
monitor's time-dependent director or multi-car framing.

The matrices are renderer metadata: simulation snapshots and compressed scene
histories retain them without modifying RAM or recorded inputs. Smooth playback
blends the matching histories' framing; an older-history camera cut uses its own
captured rig. Alternate views select the native settled framing immediately,
without running the game's camera-transition simulation. Missing rigs use the
existing unavailable-target/recorded-view fallback rather than an approximate
camera pose.

Rival rigs also retain their recorded model-to-view pose and distant-car model.
If the followed rival was culled from the initial display list, replay uses this
pose and submits the missing body through the normal replay-model path, including
its wheels and cockpit parts. This keeps restart on the selected rival from
position zero instead of briefly showing the recorded player's camera. Matching
histories interpolate the retained pose, and an already captured body is not
submitted twice. Initial arcade snapshots without history are indexed from their
retained display list on the isolated presentation machine, so visible cars are
recognized too. No simulation reconstruction or RAM writes are needed.

Automatic recording waits for the countdown's first submitted car-camera display
list before capturing its initial scene and, in diagnostic mode, its matching simulation checkpoint.
Entering phase 12 alone is too early: the preceding sky-only picture has no
car-camera rig. Starting capture at the usable frame keeps rewind-to-start
on the selected rival while preserving every subsequent recorded RAM hash.

Recording ends immediately before the first display list containing the GAME OVER
model (`0x100ede`), rather than waiting for results phase `0x1c`. The pending frame
is discarded before scene capture; all retained frames keep their original RAM
hashes and any diagnostic checkpoints. The live game continues normally. The ROM-backed local-host
regression verifies the exact preceding frame and checks every recorded scene for
absence of the lettering with zero simulation CPU calls during scene playback.

Distant rival copies use a stable car-record key so their local poses, and the
replay camera anchored to them, interpolate between recorded updates as well as
the parent scenery matrix. Same-model pairing cannot substitute another car's
pose for a keyed record, even when the cars are close together.

Fractional rewind can request a moment before the current snapshot's older
display-list endpoint. The isolated renderer temporarily selects the preceding
history pair for that draw, rather than clamping the blend and holding a frame.
It moves the histories without copying their scene vectors and restores them
afterward; cameras, world geometry, keyed extras and sky all use the same pair.
If no preceding history exists, the recording's first endpoint still holds.
ROM-backed nonvisual checks compare forward and reverse presentations at the
same fractional timestamps across list boundaries, for player/rival external
and cockpit views, while verifying unchanged RAM and zero simulation CPU calls.

Pausing preserves the clock's signed fractional presentation offset instead of
resetting it to an integer scene boundary. Paused host loops do not consume pending
frames, and resuming forward after reverse playback carries the negative offset
until playback reaches the current scene's integer time. Entering paused replay
from live play initializes this offset from the last shown live timestamp.
Both single- and multi-cabinet paths use the same offset. ROM-backed nonvisual
checks cover forward/reverse pause and forward resumption for player/rival
external/cockpit/broadcast views, plus live entry timestamps and both native sky axes for all
four player views. These checks do not establish pixel-identical live/replay
appearance, which still requires manual inspection.

Car-switch regressions cycle all captured targets at fixed fractional timestamps,
including cockpit views with player-model rivals and both broadcast views, in
Arcade and Smooth modes.
Returning to a car must retain its camera matrix, sky scroll, projection, submitted model
identities and model transforms; switching directly must also match a freshly
loaded scene. These are nonvisual state comparisons, not screenshot comparisons,
and verify unchanged RAM and zero CPU calls. Optional before/other/returned
captures support manual inspection of visual glitches separately.

When rewinding with a rival selected, the shared scene-playback controller checks
each crossed video frame, including frames skipped at high speed, and the final
fractional presentation time. Camera-only probes use the renderer's actual
history, cut and native-rig selection without drawing pixels or running CPUs.
On an available-to-unavailable transition, playback restores the last valid
scene, clears pending fractional time and pauses without changing the car or view.
Intermediate loads do not draw; Arcade redraws only the final accepted scene.
Player-camera rewind and forward playback retain their existing behavior.
Nonvisual regressions cover single-frame availability gaps at quarter/normal/4x
speed, Arcade/Smooth modes, fractional-history boundaries, forward resumption,
switching back to the player, unchanged RAM and zero CPU calls.

Replay cockpit parts include the native instrument faces and RPM needle as well
as the wheel and hands. Human-driven cars use their recorded +15E engine speed
and the FF51E7/FF0D84 angle conversion and clamp, not the original player's HUD
needle. AI rivals do not update RPM or gear fields. Their needle instead uses
presentation-only estimated RPM from recorded +44 travel per update, FED240's
native gear ratios and speed conversion, and FEDACA's automatic upshift thresholds.
This stateless estimate remains repeatable when seeking or rewinding; it does not
reconstruct AI engine simulation. Nonvisual checks cover moving AI recordings,
stopped/reversing/high-speed readings, native human RPM and unchanged RAM.
The renderer supplements only missing parts, so a recorded cockpit
does not draw duplicate instruments. External views do not receive these parts;
the screen-space game HUD is hidden during replay. No RAM writes or simulation
CPU calls are involved.

Each native rig also records absolute sky scroll for its car and view, including
look-back. Horizontal scroll follows the native heading/32 rule; vertical scroll
retains the player's pipelined native height, or uses the followed rival's own
body pitch with the native -384 sine rule. Matching histories interpolate this
metadata with shortest-path horizontal wrapping. Replay positions the complete
panorama directly, rather than adding a relative 3D rotation to the recorded
player's delayed tile scroll. This avoids inherited camera cuts, wrong-car sky
motion and the tile fallback's 24-pixel clamp. The panorama path runs at native
resolution too, and prepares immutable replay skies immediately when seeking.
VR's three track panorama records are used for replay cameras and, when Background
filter is Smooth above 1x, for live play; with the filter Off, live rendering retains its
original tile path. In widescreen that live path stretches
the 4:3 tile sky across the width, so replay draws the panorama with the same
horizontal stretch: the picture's 4:3 span of panorama columns across the full
width, in both the CPU copy and the GPU sky commands. Without it, pausing into a
replay swapped the stretched clouds for wider, unstretched ones.
Nonvisual checks cover native scroll parity, serialization, wrapping and panorama
copy coordinates; appearance is checked manually, without pixel comparisons.

The player's horizontal sky also preserves the native per-video-frame pipeline.
FE48DC observes independent quantized heading inputs for all four player views;
recorded camera changes therefore cannot supply another view's heading.
Direct video frames display the preceding input, while mixed frames average
current and preceding inputs. Captured histories retain both the current scroll
and its next-frame prediction. Replay samples the selected view at the shown
fractional timestamp and corrects its panorama modulo 512, preserving the
2048-pixel full-turn quadrant. Display-list yaw alone is insufficient: it caused
about 3.5 native pixels of horizontal error in cockpit and high-external views.
ROM-backed live-to-paused checks now require both axes to match within 0.003
native pixels in all four views. Manual inspection checks the cloud placement
separately; the nonvisual assertions do not establish overall visual equivalence.

ROM-backed nonvisual checks select each live camera through cabinet inputs, let
its transition settle, and compare the captured body-to-view matrices with the
game's submitted matrices (maximum component error below 0.003). Additional
checks cover moving-car samples, rig serialization, interpolation, older-history
selection and look-back. All four live/replay view pairs were manually inspected
with smooth motion both off and on; no automated image comparisons are used.
Broadcast regressions check all 19 native trackside positions and zooms across
the three courses, section endpoints and helicopter fallback. Scene checks
exercise switching, seeking, fractional rewind and pausing for player and rival
broadcast views, with unchanged RAM and zero simulation CPU calls.

Brackets and controller LB/RB cycle available captured cars in car-slot order,
not race position. The remappable Camera control offers six views for the
player. Arcade rivals have five external views; selecting one from the player's
cockpit selects external view 0. Player-model rivals retain all six views.
Selection persists across seeking and reversal.
Both host entry paths initialize a renderer-only camera selection from the loaded
entry frame before activating playback. Leaving the override unset until the
first viewer camera input would instead reproduce every recorded camera change.
Initialization selects the original player and does not change recorded inputs
or RAM; subsequent scene loads retain the viewer's selection.
If geometry is missing, the selection remains, the recorded view is used and the
banner reports the target unavailable. Cycling can recover to the player even
when it is the only remaining captured car. Isolated replay presentation hides
the game's HUD tile layers, screen-space models and above-HUD objects in both
whole-frame and GPU-parts rendering, including recorded-camera fallback.
Background/sky layers and world-space cockpit instruments remain visible.
The host's replay controls are separate and remain available; live rendering
and recorded RAM are unchanged.
Availability also uses an atomically published renderer result, so a camera cut
holding an older history without the target reports the recorded-view fallback
even if the newest captured history already contains that car. Host notices do
not read the rendering worker's mutable interpolation-selection flags.

Focused nonvisual checks cover body and composed-extra anchors, HUD exclusion,
missing-target reporting across history cuts and single-target recovery. Native and interpreter
ROM-backed tests cover cockpit transitions, target wrapping, out-of-order seeks,
smooth and non-smooth rendering, unchanged RAM/live state, rejected live-machine
overrides and zero CPU calls. The actual game build matched `vr-native`.
Player and rival views, CPU ray tracing and narrow/wide replay banners were
manually inspected; no automated screenshot or rendered-pixel comparisons were
used. The graphics test executable has a separate manual-only
`--replay-notice-pictures OUTPUT_DIRECTORY` selector that exports the real menu
and replay notice without running its automated graphics checks.

#### Integrating Player-model rivals

The current Rival cars option is now synchronized into isolated replay through
the existing render-settings refresh path. It is not restored from a scene, so
changing it while paused or seeking keeps the current preference and requests a
redraw. Player mode allows the rival cockpit preset and preserves it when
switching cars. Returning to Arcade while in a rival cockpit selects external
view 0; the recorded player's four views remain available in either mode.

Player-model replacement maps near and distant rival descriptors to the detailed
player body (player table field 4). The selected replay rival instead uses the
player nose (field 8) in cockpit. Both reuse the existing livery-5 surface-paint
mapping and cache. The recorded player is rendered externally when following
another car's cockpit, rather than incorrectly replacing its body with a nose.

ROM-backed descriptor checks cover near and distant source models for two rival
slots, both replacement views and preservation of the recorded player's body.
Native and interpreter replay tests cover both model modes, all four detailed
views in smooth/non-smooth playback, settings persistence across seeks and
cockpit fallback when the option is disabled. RAM and live state remain unchanged,
scene playback executes zero CPU calls, and the actual game build matches
`vr-native`. All four views for cars 2 and 16, non-smooth cockpit views and CPU
ray tracing were manually inspected without automated pixel comparisons.
For each Player-model rival, all four missing wheel assemblies are added
relative to its body transform, including in live play and replay. The renderer follows
FF10F1: ROM offsets at FD3856, the car's recorded steering at +162 and wheel
spin at +B4, suspension tilt at +E5/+E9, and detached-wheel flags. It uses the
original front/rear left/right wheel descriptors, applies steering only to the
front pair and the arcade's 1.2x rear-wheel width on the undamaged path, and skips
a wheel already present in the selected replay history, including extra objects.
The original combined wheel model selected from FF13B9 is suppressed for these
rivals; retaining it alongside the four detailed assemblies draws a second,
displaced set. This applies equally to arcade-listed and supplemented cars.
Arcade-model rivals and the recorded player's wheels retain their existing behavior.
ROM-backed nonvisual checks count the wheel models in solo and linked live play
and replay with smooth motion on and off, including a linked human rival,
distant LOD cars and unselected replay rivals.
A Car 9 first-corner trackside fixture was also manually inspected: it shows one
four-wheel set, with no displaced duplicate assemblies before this extension.
The extension has not been manually visually checked.
The detailed replacement body does not include rear wheels; these must be added
alongside the front pair. No simulation calls, RAM writes or additional recorded
scene fields are involved.

Cockpit replay also supplies the separate steering wheel, gear lever, gloves and
forearms from FF0D84 when they were not captured. This applies to the recorded
player even with Arcade rivals, and to followed Player-model rivals. Wheel and
arm rotation use the recorded player's steering value at 501060 or a human-driven
rival's signed 16-bit steering accumulator at +10D, with the recorded hand-pose
index at +1AC. The native human-driver mask at 40D833 distinguishes AI rivals,
whose steering input remains zero. For these cars, the cockpit animation estimates
steering from the wrapped heading step (+2C minus the previous body yaw at +4E,
after removing its +E7 body offset),
distance per update (+44), and the ROM's front/rear axle separation. It uses a
nominal 4:1 cockpit/road-wheel ratio and clamps to the native cockpit input range;
this is presentation-only estimated steering, not recovered AI driver input.
Stopped AI cars center the wheel. The calculation uses only each scene's saved
RAM, so seeking and reverse playback do not depend on previously viewed frames.
Existing captured parts are retained without duplication. All native replay
views anchor to the body/nose rather than the offset external-driver target;
cockpit views omit the external driver model that can obstruct the cockpit.
When changing a cockpit recording to an external replay camera, the model filter
retains all four captured road-wheel assemblies. Only cockpit-only parts are
hidden; existing wheels are neither removed nor replaced with synthetic copies.
ROM-backed checks cover this transition in all three external views with smooth
motion on and off, retaining unchanged RAM and zero scene-playback CPU calls.

Manual exports include a scene recorded in an external view, then reloaded as a
player cockpit with explicitly synthetic neutral/left/right steering, as well as
rival cockpit fixtures in both motion modes. Steering wheel and gloves were
visually inspected; fixture rendering leaves loaded RAM unchanged and executes
zero CPU calls. The original captured cockpit is exported separately for manual
reference.

ROM-backed checks cover both steering signs, wheel offsets, spin, descriptors and
damage omission. The sampled AI rivals have zero in their recorded steering field;
no steering is invented from the player's inputs. Left/right turning was manually
inspected using explicitly synthetic captured-scene fixtures, separately from the
unaltered race, in cockpit and external views with smooth motion on and off.
Rear-camera fixtures were also inspected: external look-back swings around the
car, cockpit look-back turns in place, and release restores the selected preset.
The remappable look-back action now reaches the isolated replay machine after
scene loading, including while paused. Previously the replay camera transform
overrode the rear-view transform. Native/interpreter checks retain unchanged RAM
and live state, zero scene-playback CPU calls and deterministic hash verification.
The recorded screen-space game HUD is shown only in game views following the
recorded player, never for another car or the broadcast cameras. Broadcast views
retain their LIVE Monitor caption and car panel. H or X/Square hides both the
replay HUD and the wheel/pedal indicators, independently of replay progress.

## VR's LAN rooms

The desktop's on-demand VR session also supports an experimental two-to-four-computer
linked session. `src/host/lan_session.h` wraps a pinned BSD-licensed arcade-lan
revision (provenance and local changes in `third_party/arcade-lan`). It owns
discovery, membership and transport, advancing the library's protocol clock at its
expected 60 Hz independently of rendering and simulation. Pending datagrams are
also received between those ticks so a cabinet waiting for its peers need not
wait another full protocol period. The library's small `max_devices`
extension limits admission to four devices, one racer on each.
The vendored linked transport also learns not-yet-direct peer addresses from later
room lists: START can precede the list containing another newly joined guest.
Without that refresh, some guests can reach the host but never each other.
Same-computer peers can also converge from a LAN route to a same-port loopback
source; strict IP pinning otherwise deadlocks mixed LAN/loopback discoveries.
Changing to a new remote source IP or port is still rejected.
The room host and the arcade master are distinct roles: a library room migration
never changes an active cabinet ID.

The linked waiting-for-entry screen (phase `0x0e`) stays at 4:3. Its beach is a
fixed-width photographic tilemap, not a seamless panorama. VR disables both
widescreen layout and narrow-screen backdrop extension for this phase, reusing
the renderer's black side bars in whole-frame and GPU-parts composition.

`src/host/model1_lan.h` advances one machine locally, ticks the board at vblank and
publishes outgoing records independently of simulation, including while paused.
`src/machine/link_packet.h` encodes 490 bytes: a versioned header with
generation and sequence, master status bytes 6-15 and the cabinet's 452-byte output
record. It does not send the whole 4 KB board RAM. Received blocks are checked for
size, version, cabinet ID, generation and ordering. The original board code
reconstructs the receive slots and retains unpublished records as before.
Master/slave board modes remain 1/2; cabinet identities are separate, numbered 1-4.
The host's active-racer mask is authoritative. Departed guests retain their slots,
with their last valid car pose/model data but no participation votes or control;
survivors never renumber during a session. The current race can still display the
departed car, but subsequent races exclude it. Zeroing the entire record is unsafe:
the ROM continues copying model pointers and can build an invalid display list.
The board keeps its original slot count so the ROM can still index remaining
cabinets by their stable IDs.
Each packet also carries the board-frame counter. Simulation waits for every
active peer to reach its current board frame, rather than allowing slower machines
to lag through race initialization with uninitialized car-model pointers.
Waiting for peer data does not reset the simulation clock or discard queued audio;
both can worsen stalls and sound cuts in a linked session.
Each completed frame publishes before display presentation, and brief waits for
peer frames defer presentation so vsync does not repeatedly delay network polling.
In an experimental Android-to-Mac CPU-rendered VR session, this raised simulation
from roughly 32 to 57-58 frames/s.
The Android multiplayer host also skips unshown arcade pictures and
uses GPU parts where available. During solo catch-up it draws only the last due
frame, but in a LAN session it cannot assume that the next due frame will be
allowed by the peer: it draws at the next picture opportunity instead. In manual
CPU-rendered 30 FPS tests VR played correctly, while heavy Wing War scenes still
showed roughly 19-23 presentations/s despite often reaching 57-58 simulation
frames/s. In smooth-motion mode the Android multiplayer
host can now run the next frame on a worker during presentation, both solo and
over LAN. It checks peer readiness first, joins the worker before accessing the
machine again, and handles audio and publication on the host thread. It remains
synchronous for 30 FPS, linked local cabinets and the Live Monitor. Nonvisual
CPU-rendered desktop LAN tests exercised the worker for both VR and Wing War,
including pause and disconnect handling; they do not establish Android performance
or visual correctness. In a manual CPU-only Wing War test at 120 FPS and 2x,
the user reported poor performance: heavy scenes produced roughly 9-20
presentations/s, with picture preparation averaging about 35-100 ms. Simulation
was usually much cheaper, and the worker ran 607 frames during that session.
In a separate manual GPU-enabled Wing War test at 60 FPS and 2x, the user
reported performance close to 60 FPS; sampled windows showed roughly 50-60
presentations/s. This test used Vulkan and GPU composition, with automatic
pixel comparisons disabled for manual visual testing. The sessions were not
matched, and the report did not establish visual correctness or LAN performance.
When GPU parts are available, the worker can also start mid-picture after
`machine_free` releases the machine; a capture needed by that frame is
deferred until the worker has joined and the picture has been submitted.
The Wing War LAN test exercises this handoff without inspecting pixels.
In manual Android-to-Mac LAN sessions with GPU checks temporarily disabled,
the user reported that VR and Wing War gameplay, graphics, controls and audio
worked, including pause and reconnect. Backgrounding a phone in a two-player
session ended the race as expected. The Android shutdown logs recorded 2,777
VR and 2,778 Wing War LAN frames using the early worker. In a separate
Android-to-Mac Wing War session, the user observed under 30 FPS on the Mac
waiting screen. Phase `0x09` measurements showed about 57-58 simulation frames/s
but only 26-27 presentations/s; emulation averaged about 2-3 ms/frame and picture
preparation about 2-4 ms/view. Native fallbacks occurred in that session, but
the presentation rate remained low even in windows where their count did not
increase. The host had deferred pictures for up to 33 ms while waiting for LAN
frames. It now polls briefly for a peer for up to 2 ms from the start of each
wait, rather than delaying pictures based on the last presentation, without
relaxing peer readiness. A repeat manual Mac/Android session with both changes
showed about 60 presentations/s on the Mac waiting screen and zero fallbacks
there; the user reported around 60 FPS. Both diagnostic sessions disabled
automatic pixel comparisons, and they were not controlled single-change trials.
After the pacing change, a manual VR Mac/Android LAN recheck completed with
good reported performance and working pause/resume and disconnect. Sampled
active windows showed about 60 presentations/s on the Mac and 84-118 on the
phone at its 120 FPS setting; the phone logged 1,948 LAN ahead frames. GPU
pixel comparisons were disabled in the temporary diagnostic builds. In the
nonvisual VR desktop lifecycle test, macOS hidden-window presentations took
about 140 ms each, delaying boot past the scripted Start events. The test now
uses SDL's dummy video driver and CPU composition; it reaches the race and
passes the LAN lifecycle without pixel comparisons.
The linked cabinets previously booted at game speed even though their pictures
and audio were suppressed. A Wing War Mac diagnostic showed roughly 12 seconds
of preparation. The host now runs linked boot frames in small batches as fast
as it can, polling the network and retaining the peer-frame readiness check. Once
boot completes, it resets the audio frame clock and returns to normal pacing.
In the nonvisual VR four-player desktop lifecycle test, all four cabinets
completed boot in about 0.70 seconds, compared with about 4.81 seconds before
acceleration. The test staggers room searches: simultaneous searches on one
Mac share a discovery port and some guests may not receive the room.
A manual VR Mac/Android session logged 1.94 seconds of linked boot on both
devices. The user reported slow, interrupted game-over sound and a slow title
on both while linked. A repeat with the startup acceleration disabled produced
the same reported slowdown: in results phase `0x1c`, the phone's diagnostic
logged whole-picture rendering at roughly 43-65 ms per picture and both
cabinets slowed to about 35 simulation frames/s. This comparison does not yet
identify which whole-picture fallback is responsible. Both diagnostic builds
disabled automated pixel comparisons; the original phone app and settings were
restored. An Android trace from the baseline run contained 225 3D draw
submission slices over 30 ms, peaking at 64 ms, in a roughly 13-second interval.
The trace suggests that submission is expensive during the slowdown, but does
not by itself identify the whole-picture fallback.

The line-scroll fallback had applied to the entire results screen, even when
its interpolated slide could be composed from the 2D layers. It now uses GPU
parts in that case, retaining whole-picture rendering when a slide needs
per-row render-resolution positioning. A nonvisual linked-ROM test exercised
both moving and stationary results slides without changing their scroll state.
In a manual Mac/Android LAN repeat, the user reported smooth game-over sound
and correct results graphics. Sampled phone results pictures used GPU parts
and took about 4-7 ms to prepare, versus 43-65 ms in the baseline; adjacent
phone simulation windows ran at about 57-58 frames/s. The temporary diagnostics
disabled automated pixel comparisons, and the original phone app and settings
were restored.
In a nonvisual dummy-video test, both Wing War cabinets completed 596 boot
frames in about 0.75 seconds. A manual Mac/Android session logged 2.01 seconds
on the Mac and 1.99 seconds on the phone; the user reported about three seconds
overall and gameplay was fine. The temporary diagnostics disabled automated
pixel comparisons.
An extended nonvisual linked-ROM test reproduces the prolonged wait and later
start sequence for both cabinets. With the additional native entry hints it
matches the interpreter for 26,184 frames without fallbacks.
Android now uses the multiplayer host by default for supported VR and Wing War
modes, with the single host retained for incompatible modes. The user checked
gameplay and the Game, Controls and LAN menus in marker-free Android diagnostic
builds, again with automated GPU checks disabled for manual visual testing.
Empty library heartbeats protect the roster
while the ROM is still enabling its communication board, and heartbeats and pause
control continue while waiting. The host can retire a guest stalled behind it for three seconds even when
that guest's networking still responds.

An acknowledged arcade-lan START supplies a ROM/build fingerprint, session generation
and shared language/race-type/course settings. Each cabinet validates these before
publishing any board data. The board does not tick until the first valid peer block,
so both sides must accept the preparation before the arcade link comes alive.
The fingerprint is a compatibility check, not authentication. This is a trusted-LAN
feature, not an internet service.

LAN preparation hides the arcade boot/settings screen and discards its audio,
as normal PC startup does, until `past_boot()` becomes true. Unlike local startup,
it advances through the event loop so discovery, peer data and disconnect handling
continue; the window stays black with the normal preparation popover.

Networking continues behind menus; in-game inputs are released while navigating.
Only the session host can pause both cabinets, through its menu or P. Resume uses
three one-second countdown steps; each is retransmitted until the peer acknowledges
its epoch, state and active mask before advancing. Every remaining guest echoes host control state and
cannot initiate pause/resume. Countdown timing uses local monotonic time, not
synchronized OS clocks; transitions reach the guest with network latency, not
frame-exact lockstep. Opening the host menu again cancels the countdown.
Packet and discovery protocol version 3 excludes older two-player builds.
The service inputs, fast-forward and local reset are gated during linked
play. Startup allows fifteen seconds for the first board packet; after that, the
host removes guests after departure or three seconds without valid data.
Other racers continue while two or more remain. Host loss, local suspension or
fewer than two racers ends the session, resets survivors to standalone and leaves
each hosting an empty room.
Original EEPROM bytes are used for saves throughout the session and restored on
leaving, so session roles/settings do not replace standalone preferences. Normal and
Grand Prix rankings have separate sidecars. Local linked players merge their rankings
with the solo leaderboard after all players return to attract mode, preserving concurrent
name entries; LAN cabinets keep their own. Existing shared rankings migrate to Normal.
Grand Prix starts with the arcade's default ranking times multiplied by four to match
its 20-lap races.
The host also extends the arcade ranking-time formatter to two minute digits: the
original prints only the last digit, so times of ten minutes or more wrap visually.
Two-digit times move one tile right to leave space after the initials; single-digit
times remain centered under GOAL TIME. Stored times and ranking comparisons remain unchanged.

`make test-host-lan test-vr-lan` checks discovery/join/capacity/start, block delivery,
host departure, socket reopen and packet encoding without ROMs or pixel checks.
`build/bin/vr_lan_test --roms build/vr` runs independently paced cabinets through ten
race cycles. `--impaired` adds seeded loss, delay, duplicates, reordering and 200 ms
gaps; `--grand-prix` uses the existing feedback-driven driver for Grand Prix and
can be combined with `--impaired`. `--players 2|3|4` selects the cabinet count;
`--dropout` removes a guest during a race and exercises the next race (cabinet 2
in a four-player session, to verify non-contiguous surviving IDs).
`make test-vr-lan-desktop` exercises two real host processes through their menu/event
path with CPU rendering and no screenshots or image comparisons. These checks do
not establish cross-machine discovery or visual quality; those require manual
two-computer validation.
The desktop regression uses wall-clock `M1_EVENTS_MS` events so different rendering
speeds cannot move guest checks outside the host's pause windows.
`make test-vr-lan-desktop-four` runs the same nonvisual desktop path with four
processes, including guest departures down to two and last-racer teardown.

## VR's local multiplayer entry and disconnect handling

The local-cabinet host is shared infrastructure, but games must explicitly opt in through
`game_host::local_multiplayer()` after implementing their linked roles, boot readiness and safe
join handling. The host obtains the title, recompiler map, backgrounds, default frame rate,
diagnostics and multiplayer menu descriptions from the registered game and its host.
Live Monitor and LAN are separate game capabilities; VR supplies its LAN configuration and
diagnostic fields. The local capability also declares the maximum player count: VR supports
four, while Wing War retains its two-player limit and no monitor. Wing War's separate lifecycle
test verifies its policy of retaining linked play when Player 2's controller disconnects.
`make test-vr-local-host` and `make test-vr-local-host-desktop` cover the capability contract,
viewport coordinates, and the nonvisual VR solo, join, disconnect and reset paths. A test host layered
over VR also checks game-specific menu callbacks, per-player options and sound settings, and
per-cabinet sidecar persistence. The local host obtains its link session from the game's host;
VR supplies an M1COMM session, while another game can provide a different transport. The Model 1
LAN adapter accepts a game-specific peer-retirement policy: VR preserves the departing car's pose
and clears its participation data. Without a retirement policy, a peer loss ends the session rather
than inventing game state. LAN still uses the Model 1 packet and board protocol and requires separate
validation before another game can opt in.

Local play is an on-demand mode in the normal VR PC launch, and it boots only one cabinet.
The first controller to press Start claims Player 1 and starts solo play, regardless of
connection order. Instance-ID claims keep that assignment stable across periodic scans,
including when both controllers have identical GUIDs, without changing saved pad choices.
The Controls menu can explicitly reassign pads; returning to solo with a reset clears the
first-Start latch. Keyboard Player 1 Start also establishes solo play, while the separate
Player 2 Start key remains an explicit join shortcut.
Start on another controller queues a join, which starts the next linked cabinet at the
next safe attract-mode or course-selection point, up to four players.
Joining during course selection restarts all active cabinets into linked course selection;
a join requested during a race waits without interrupting it. The controller's device ID
is retained with that request; if it disconnects while queued, the join is cancelled.
Keyboard-initiated joins remain available and are not tied to a
controller's connection lifetime. `--split-screen` remains available to explicitly select
split-screen layout behavior.

With three players and Live Monitor off, Player 1 gets the full top half and Players 2
and 3 split the bottom half, regardless of the two-player split orientation. With
Live Monitor enabled, it occupies the top-left quadrant and Players 1, 2 and 3 occupy
the remaining quadrants in reading order. Four players use four quadrants in player
order. Joining Player 4 disables Live Monitor; the menu prevents enabling it with
four active players. Player views are renumbered consecutively after a disconnect,
but this does not change the ongoing race's cabinet IDs.

### Preserving a race when a controller disconnects

A controller disconnect removes only that player's view and controls, including when
the departing controller belongs to Player 1. Remaining players continue the same race;
one survivor gets a single-player view rather than an immediate standalone reboot.
The host compacts the active cabinets and controller assignments, preserves their
settings, and saves the changed player-slot bindings. It does not reset surviving
machines, their frame clocks, or the original communication-board IDs during the race.

`local_cabinet_link::retire()` lets VR retain the original scanline-lockstep session
while applying its game-specific retirement policy. Departing cars retain their last
published pose and model data, with participation data cleared. The original master
also publishes live race metadata: `FE1670` reads the master record's roster, timer
and lap status. Clearing that data as if the master were an ordinary departing slave
would destroy the survivors' race state. The local policy therefore preserves it,
while retiring the master's player participation.

Retired cabinet instances stay alive until the surviving players reach a safe demo or
course-selection point. Their inputs are released, rendering is disabled and audio is
muted and discarded, but their CPU simulation continues to maintain the original link
and master clock. A smaller layout therefore reduces rendering work without immediately
reducing emulation to the cost of fewer cabinets; a single-player view during an ongoing
linked race is not yet true solo mode. At the safe point, the host destroys retired
instances and rebuilds the surviving session with consecutive IDs. With one survivor,
it resets into standalone play; with more, it remains linked. The app itself is not
restarted. Joining remains deferred until a safe point, and explicit reset/menu-removal
actions retain their restart behavior.

`make test-vr-local-retirement` runs a real-ROM four-player race, removes a slave,
the master and another slave, and verifies that the final survivor keeps its race RAM,
frame-clock progression, original ID, movement and results. The nonvisual desktop
lifecycle test also checks four-to-three-to-two-to-one removal during an actual race,
and three-to-two-to-one with Live Monitor. It requires phase `14` throughout the
disconnect sequence, advancing machine frame numbers and no reset, then separately
checks safe-point cleanup, controller-binding persistence and rejoining. These checks
do not establish visual correctness or measure the performance savings.

Like the single-cabinet host, the local host listens for joystick as well as gamepad
connection events and reconciles controller assignments once per second. This retries
staged Bluetooth opens and recovers missed hotplug events without reopening active pads.
Button-down events from an unassigned controller also trigger reconciliation before the
button is handled, so a short Start tap is retained even before the next periodic scan.
The regressions attach identical SDL virtual gamepads, discard their connection events,
and check both a held Start button and a tap released before event polling to verify
discovery and joining through the real input path. The four-player lifecycle checks
also exercise out-of-order controller claims and removal of the original Player 1.
For physical-controller diagnosis, `M1_INPUT_TRACE=1` logs gamepad button-down/up events,
both controller assignments and Start bindings, menu state, and whether joining is pending
or currently allowed. It does not change input handling.

The ROM-backed split-screen regression exercises both disconnect cases as well as a
successful controller join, solo boot, deferred joins and reset/rejoin. It opens the local
settings menu, changes antialiasing and verifies the setting is saved in the usual VR
settings file. The menu exposes shared render scale, antialiasing, aspect ratio, frame rate,
background filtering, scanline/CRT screen filters, CPU/GPU/Auto 3D rendering, fullscreen and
sound levels. GPU rendering is attached to each cabinet separately and its test picture is checked
against the CPU before use; unavailable or incorrect GPU rendering falls back to the CPU. The
regression changes the screen filter and 3D renderer and checks both saved settings. Its Controls pages configure each player's
controller assignment, keyboard keys, pad buttons and analog axes independently; waiting
players' bindings persist in their cabinet settings files even before those cabinets start.
Players 3 and 4 have controller defaults but no default keyboard bindings, avoiding
duplicate keys across cabinets. The regression verifies that a saved Player 2 Start key
is loaded on the next launch. It also
checks that the removed `--two-cabinets` option is rejected.

The local session also exposes VR's existing Game settings through per-player pages:
language, car color and difficulty. Race type
(Normal or Grand Prix) and course selection are shared options directly on the Game page.
Race type is also available in solo play. Solo Grand Prix sets the EEPROM link role to
Master and enables a single-racer communication board using `m1comm::tick(true)` at
vblank; Normal restores standalone play. The clock mode is retained in simulation
snapshots and replay checkpoints. Linked racers and Live Monitor keep their existing
boards and roles, and no Special cabinet type or ROM lap-count patch is needed.
VR's attract-menu tile selection also recognizes the linked recruitment screen's
LINK SYSTEM heading, recruitment text and animated racer count in both languages,
so solo Grand Prix hides those captions while the menu is open without changing tile RAM.
The recruitment text is recognized independently, keeping it and the racer count hidden
while the LINK SYSTEM heading blinks off.
The hidden region includes the extra bottom row of the Japanese caption.
Closing the menu applies each game's pending
EEPROM changes through `menu_closed()`, then synchronizes the primary cabinet's course
selection and race type to the other cabinets. A cabinet joining later inherits both before boot. A
settings restart and leaving the service menu reboot the active linked
session without dropping players; F3 retains its explicit return-to-solo behavior. The ROM-backed
regression changes Player 2's language and color, checks the EEPROM is saved and verifies both
cabinets remain linked after the settings restart. It also checks all four shared course choices,
saving during menu edits, both race types, the per-player menu layout and shared-setting
synchronization on a later join.
VR, Wing War and Star Wars Arcade omit Reset game and Service menu from their Game pages.
Wing War's linked Game page exposes only shared settings, without empty per-player pages.
F3 still resets to solo, and F2 still opens the arcade test menu outside a LAN room.
The desktop race-menu regression follows Settings > Sound and Settings > Display > Picture
in solo and linked races. It checks that Game and Live Monitor are absent, sound changes
persist, and menu navigation preserves the active players and race without a reset.
Player 1 reads and writes the original single-player save files in the game's data folder, so
enabling on-demand local multiplayer does not reset language, rankings or other saved settings.
If an original save file is absent, its interim `two-cabinets/1` counterpart is loaded and
migrated on the next save; an existing original file takes precedence. Additional player slots
use separate saves under `two-cabinets/2`, `two-cabinets/3` and `two-cabinets/4`.
The regression verifies migration and original-save precedence
using an English save alongside a stale Japanese cabinet-1 save.
While two players are active, the main menu also offers Remove Player 2. It closes the menu,
applies pending settings, saves both cabinets and uses the same return-to-solo reset as F3.
With three or four players, the action is named Return to solo play and removes all
additional players. Unlike controller disconnection, these are explicit reset actions.
The controller remains available for a later Start-to-join request. The regression verifies
removal, saved Player 2 color, rejoining and absence of the action in solo mode.
The local-session renderer enables VSync, matching the original single-player host. With
separate cabinet windows only the primary renderer waits for refresh, avoiding two waits in
one loop. The desktop regression checks the renderer's reported VSync state and uses explicit
close events so its event timelines do not depend on the refresh rate.

### Verifying the original Live Monitor

Virtua Racing's service-menu **LINK ID** has four values: **NO LINK**, **MASTER**,
**SLAVE**, and **LIVE** (0 through 3). LIVE is EEPROM byte `0x0c`, value **3**
(word 6's high byte), mirrored at work RAM `0x40dc8c`. The service field handler
at `FC5EC4` cycles these four values; the label table is at `FC8166`. This is not
the separate monitor-aspect setting. The EEPROM checksum must also remain valid.
The ROM's link setup at `FE6CBF` translates LIVE to communication-board mode **0**
(relay), without changing the saved role of 3. Standalone role 0 is not LIVE.

`make test-vr-live-monitor` boots three fresh machines as MASTER, SLAVE, and LIVE,
using the local extracted ROMs. It changes only in-memory EEPROMs with the normal
checksum helper, never reading or writing player saves. The racers run the existing
two-cabinet link protocol in scanline lockstep. `linked_pair` accepts an optional
third machine as a receive-only relay. At vblank it feeds the same pre-exchange
snapshots to both racers and the relay through the communication-board HLE;
the test no longer writes directly into the relay's shared RAM.

Communication-board mode 0 receives both ready racer blocks in slots 1 and 2,
plus the master's status bytes 6-15. It reports relay ID 0, racer count 2, and
the normal alive/status flags. It never publishes its own block or calls the
racing transport, even if its local publish flag is set. An unready or rebooting
relay does not stall the racers. Invalid source roles fail the relay explicitly;
reset or re-enabling the board clears that failure. This remains a two-racer local
HLE, not full communication-board firmware or a network relay transport.

The 7,000-frame probe checks relay ID 0, two racers, distinct moving player positions
received by the monitor, multiple broadcast camera targets, rendered 3D, and nonzero
audio output, then independently reboots the relay while the racers keep exchanging.
Each scheduler call advances all three machines by exactly one frame, with per-scanline
checks that no machine gets ahead. A second three-machine session executes CPUs in
reverse order and delivers the relay's data before ticking the racers, still using
immutable pre-exchange snapshots. Across all 7,900 frames, including monitor reboot,
both sessions must match each machine's work RAM, battery-backed RAM, remaining CPU
cycles, frame/scanline counters, link RAM/flags/ticks, camera target, and audio samples.
Sampled player and monitor pictures must also match pixel for pixel. This verifies
execution-order independence without adding an execution-order setting to the host.
`make test-vr-link` also checks the relay protocol without ROMs, including unpublished
blocks, master-only status, alive flags, invalid roles, and reset/failure recovery.
Screenshots in `build/vr/live-monitor/` show the original helicopter
view, **LIVE** banner, and **mr. VIRT MCPOLYGON.** portrait and on-screen commentary
during a player race. Camera direction and broadcast overlays come from the ROM;
no custom camera director or commentator was added.

For an interpreter comparison, run:

```
build/bin/vr_live_monitor_test build/vr build/vr/live-monitor-interpreter --interp
diff -rq build/vr/live-monitor build/vr/live-monitor-interpreter
```

The native and interpreter runs produced identical sampled PNGs. Native execution
still uses interpreter fallbacks, including the LIVE-specific path at `FEE66B`;
the probe reports fallback calls separately for each machine. Nonzero audio is
verified, but spoken commentary has not been verified by listening. This establishes
the ROM's broadcast path through the local link HLE, not complete relay-device
fidelity.

#### Desktop Live Monitor

The linked attract's "RACE AGAINST OTHER PLAYERS!" notice uses a line-scrolled,
split-map overlay (phase `07`). Like the results banner (phase `1c`), its text now
slides from the widescreen edge without clipping at the original 4:3 boundary or
wrapping extra copies. The settled artwork retains its original size and position.
In smooth-motion mode these overlays also interpolate their per-line scroll positions
at the delayed presentation time. Scroll samples retain the game's two-video-frame
cadence, with a stationary endpoint so the text stops at its original position.
Only the configured linked-notice and results phases use this path; map switches,
large scroll resets and the original 30 FPS mode are not interpolated. The layer
cache and GPU composition generations follow the presentation time, and paused
redraws retain the same scroll history. This applies at 4:3 as well as widescreen;
positions are rounded to native tile pixels to keep the lettering sharp.
The linked ROM regression checks both the player's and monitor's complete notice
through entry and settling at six aspect ratios, 1x/2x, with matching whole/parts layers.

The local VR host's Display menu persists `live_monitor` in the primary `settings.ini`:
0 Off (default), 1 Above players, 2 Spectator window. The monitor works with up to
three racers. With one or two racers, Above players reserves the upper half of the shared window for
the broadcast and places one full-width player view or two side-by-side player views below it,
regardless of the usual split orientation. The separate resizable spectator window
does not wait for VSync; only the primary renderer waits, as with separate player
windows. If using separate player windows, the monitor also has its own window.
With three split-screen players, either enabled monitor setting uses the top-left
quadrant of the shared window. Four-player sessions cannot enable the monitor.
Both layouts use the same scanline-synchronized receive-only instance. Solo mode
links one master and the monitor, with racer count 1 and relay ID 0, without a hidden
slave or a synthetic racer block. The board loops the master's published block into
its own receive slot and copies the same pre-tick snapshot and master status to the
monitor. The ROM-backed test runs another 15,000 frames in this mode with the existing
Beginner-course driver, requiring actual broadcast polygons and matching player positions
(allowing the ROM's sub-unit extrapolation between publications). Reversed CPU and
board-delivery order must match RAM, audio, link state and sampled pixels here too.
Joining rebuilds the transport and reboots the coordinated session, retaining the
monitor unless a fourth player joins. An explicit return-to-solo action also reboots.
A controller disconnect instead retains the original transport and monitor during
the ongoing race, with cleanup and rebuilding deferred to the next safe point.

The monitor's NVRAM, EEPROM, settings and GPU-start marker live exclusively in
`live-monitor/`, with no fallback to either player's saves. Its host role forces LIVE
through the checksum-preserving EEPROM helper. It never receives player bindings,
controller assignment, scripted Start pulses or service-menu inputs. The host keeps
all three monitor input ports released. Shared display settings apply to the monitor,
including Picture shape in both layouts. The host fits the entire composition to the
selected shape before splitting its viewports, rather than applying that shape to each
cabinet. Every instance derives its rendering aspect from its allocated viewport,
bounded to 4:3-to-32:9, except full-width stacked views (the monitor and, when solo,
the player) allow up to 64:9 so their half-height areas can fill even a 32:9
composition without side bars or stretching.
The machine renderer accepts this wider aspect; other host views retain their 32:9 cap.
With the broadcast above, each racer's half-width, half-height
area retains the composition's ratio (8:4.5 for a 16:9 composition). Narrower areas
preserve 4:3 with black bars, without stretching or cropping. The spectator window
applies the selected shape independently. Fit window
uses each whole window's aspect within those same bounds. It remains muted at the emulated volume stage, its audio
buffer is discarded every frame, and the final mixer includes only active players,
dividing their mixed audio by the active player count. There is deliberately no audible
commentary option: player audio only is the chosen policy.

The ROM advances AI rivals independently in the monitor. In a longer solo race, one rival
slows down in the player's simulation while its monitor counterpart continues at speed,
eventually separating by over 60 world units. Increasing draw distance cannot fix that.
For local LIVE racing, the master is now authoritative for AI cars. Before any cabinet
advances a video frame, the scheduler takes an immutable snapshot of the master's AI records.
At `FEDD6B`, after the monitor's AI update but before its pose and lap bookkeeping, the
monitor adopts those records' flags and physics/presentation prefix (`+0x14..+0x1c5`).
It preserves its own record IDs, linked-list offsets, handlers and camera pointers
(`+0x04..+0x13`), and the trailing non-AI animation state.
AI records retain their ordering between the master and observer; the original race's
human records are excluded and continue using the original link protocol. This also supplies
the race data used by the monitor's rankings and minimap, not just polygon transforms.
Snapshots apply only when both machines are racing on the same course; reset, disconnect
and other phases clear them. There is no write back to a player and no attract-state
normalization. This is intentionally a local spectator correction, not a claim about original
relay hardware fidelity. Unit tests cover every AI slot, immutable snapshots, preserved
headers, untouched humans/source, and lifecycle guards. ROM tests check every copied payload
exactly in native and interpreter execution, including the longer auto-driven race.
Reset clears the communication board while leaving the previous race phase in RAM.
Observation therefore also waits for both boards to be ready before validating the
master's cabinet ID; otherwise resetting mid-race can abort on its temporarily zero ID.
Unit tests cover master-only, monitor-only and coordinated resets. Desktop regressions
reset solo and two-player races with both monitor layouts and verify reconnection.
That race must keep every AI within 3 world units at video-frame boundaries (measured
maximum 2.783), allowing one logic-update phase offset but not accumulated divergence.

LIVE's course-selection camera differs from the racing cabinets' `TRACK_SELECT_CAMERA`.
The VR scene classifier also checks role 3 and phase `0x10`, keeping this painted
screen centered at its original proportions instead of stretching its opaque
background underneath unscaled foreground tiles. The race still widens normally.
The ROM-backed monitor regression compares every central selection-screen pixel
against 4:3 at 16:9/32:9 and 1x/2x. It also checks that the LIVE logo and camera label
move to the left edge with identical pixels, not horizontal scaling.
The commentator uses a separate viewport centered at `(405, 59)`, with bounds
`327..482` by `7..112`. VR's video traits anchor that viewport to the right edge:
the renderer translates both its projection center and clip bounds together, keeping
the portrait aligned with the already edge-pinned name and speech tiles. The regression
compares the complete portrait window against 4:3 at 16:9, 64:27 and 32:9, at 1x/2x.
Matrices in this HUD viewport are also marked as screen-space during smooth-motion
indexing. They pair only with inset copies of their models and retain their own camera,
rather than inheriting the racing camera's turn or record motion at broadcast cuts.
The ROM-backed regression checks stationary inset matrices at fractional render times,
including an injected racing-camera jump to exercise older-list extrapolation at a cut.
The ROM also has a separate submission-budget gate at `FF5E33`: if the consumed
polygon budget exceeds the limit at `5011B0` minus 150, it skips the portrait
viewport and all its models, while the name and speech tiles remain visible.
Full-detail mode bypasses this gate along with the other polygon-budget checks,
so higher-detail cars cannot suppress the inset. Arcade LOD retains the original
budget-dependent omission.

Changing between the two enabled layouts replaces only presentation resources, not
the running machines. Enabling/disabling requires a coordinated linked reset, stated
in the menu. Closing the spectator window disables the monitor and performs the same
reset without quitting or removing a player. Normal reset/removal/disconnection back
to solo saves and removes Player 2 while keeping the monitor. Pause, menu,
fast-forward and reset are shared with the players.

`make test-vr-live-monitor-desktop` exercises both layouts, settings-menu changes,
isolated role-3 saves and autosave, no monitor controls, spectator-window closure,
return-to-solo/rejoin, and shared GPU/filter/scale rendering. The graphics unit test
also checks the stacked viewport partition at odd and minimal window dimensions.

### Checking linked attract timing

Different attract pictures do not by themselves establish clock drift. The ROM-backed linked
regression now runs 10,000 link exchanges without Start, checking both cabinets' phase and camera
target every simulation frame, then runs a complete linked race and watches the return to attract.
Several initial demo/rankings cycles stay aligned. After the test race, the cabinets enter the
first demo four frames apart, but finish it together; subsequent demo/rankings phases and camera
targets match again. The test checks that alignment after the first post-race rankings screen,
while retaining the moving-peer-position and independent-runtime checks.

A separate hidden-window desktop check joins Player 2, uses Game > Reset game to remove the
automatic Start pulses, and observes a full attract cycle. Phase changes coincide despite different
absolute cabinet frame counters, which include standalone initialization before linking.
`M1_ATTRACT_TRACE=1` logs phase and camera-target changes in the local host and link regression
for diagnosing a reported mismatch. These checks cover phase/camera selection, not pixel equality,
all saved-settings histories, or every camera script's internal timer.

A hardware-owner report describes Virtua Racing's linked attracts as synchronized
([Arcade Museum discussion](https://forums.arcade-museum.com/threads/attract-sync-between-linked-cabinets.528798/)),
but does not establish exact frame timing or identical camera views. No forced RAM or screen
mirroring was added: the tested lifecycle does not reproduce a persistent attract-phase offset.

The reported mismatch was subsequently narrowed to **rival-car positions after a player race**,
not the demo's phase or camera target. Comparing XYZ positions in all 16 car records reproduces
that distinction: after results, several rivals diverge even once phases and camera targets match.
In the deterministic test (different accelerator inputs for each player), the maximum separation
for cars 1-7 over the observed subsequent demos ranges from zero to about 4.4 world units;
car 0 reaches about 39.4. This is not a measurement of screen pixels or a hardware tolerance.
The trace now reports per-car maximum separation before play and after resynchronization.
The first eight cars are bit-identical throughout the initial 10,000-exchange attract period,
which is also asserted. Other car records are measured rather than assumed identical.

#### Tracing the retained rival state

The reported case occurs after playing a two-player race and returning to attract. Comparing
rival records at each cabinet's own attract-entry boundary separates inherited state from the
four-frame difference in entering that first demo. The ROM's car initializer at `FE8A91` resets
positions and many handling fields, but does not unconditionally reset each car's rank index
at record offset `+0x123`. The racing ranking loop at `FEA743` writes those indices. After the
test race, car 0's index is 14/15 across the cabinets, and car 1's is 15/14.

A temporary, test-only experiment set the rank indices to `15 - car_index` for all 16 records
while each cabinet was in attract setup (phase `02`), without changing clocks, cameras or copying
positions. Repeating the same race then produced **zero XYZ separation for cars 0-7** throughout
the observed demos after the first post-race rankings screen. The unmodified run had reached
about 39.4 world units for car 0 and up to 4.4 for other cars in that group. This demonstrates
that retained rank state contributes to the later position differences, including rivals;
it does not establish that each rival's own rank is the direct cause rather than interactions
with other cars.

The experiment was not a complete all-car fix: records 9 and 10 still differed by up to about
2.1 and 2.2 world units, respectively, and already differed by about 1.0 and 2.3 before player
racing. At matching phase-03 entry points, rival record 2 also retained a differing halfword at
`+0xB4` (which the ROM updates independently of rank). Its causal role was not established.
These are separate limits to the experiment, not evidence that the game clocks drift.

The temporary rank writes and detailed memory dumps were removed. Gameplay remains unchanged,
as requested: phase/camera synchronization is not treated as identical rival positions, and no
new attract-state normalization, cross-cabinet RAM copying or physics reset is applied.
Exact linked arcade-hardware behavior remains unverified. The existing standalone first-demo
car-0 rank adjustment described below is unchanged.

## VR's split-screen frame pacing

The split-screen host originally polled with a fixed 1 ms delay, even though its work is scheduled
against the game's 57.52 Hz frame rate and each cabinet's picture deadline. It now sleeps toward the
earlier of those deadlines, in waits capped at 8 ms so input and window events remain responsive.
Pausing removes the game-frame deadline but continues to schedule pictures. The opt-in `M1_PERF=1`
report separates emulation, per-view rendering and composition/presentation costs, and records frame
interval percentiles, late frames and time spent idle.

For investigating uneven live-cabinet motion, `M1_CABINET_TRACE` names a CSV file written at each
host-loop pass. It records the clock and picture deadlines, interpolation moment, audio queue,
nominal and pacing rates, and CPU timestamps around picture preparation and `SDL_RenderPresent`.
These timestamps are not display scanout times. The file is overwritten on launch and finished on
normal exit; collecting it can itself affect timing. Missing timestamps are zero, unsampled
vsync/visibility and unavailable audio/interpolation values are -1, and elapsed time is capped at
100 ms. On Windows, for example, set `M1_CABINET_TRACE` to `%TEMP%\vr-pacing.csv` in Command
Prompt before starting the game. For a controlled nonvisual test, `M1_CABINET_TEST_STALL=25:20`
delays every twentieth present by 25 ms; `M1_CABINET_TEST_REFRESH_HZ=120` supplies a synthetic
refresh rate to a hidden test window. Neither should be set for a normal performance report.

`M1_CABINET_PICTURE_NOW=1` enables an experimental late interpolation sample in offline solo live
cabinet play. It projects only the picture fraction from the last game-clock sample to picture
preparation, bounded by the newest available game frame; simulation and audio timing are unchanged.
It is inactive while paused, fast-forwarding, in a menu, replay, LAN session or multiple cabinets,
and while an excessive audio queue holds the clock. The trace's `picture_sample_ns` and
`base_picture_frame` show the sample time and unadjusted interpolation moment. This experiment
does not measure scanout and requires comparison on the affected display.

To check the change, hidden-window runs used local VR ROMs, `--split-screen --scale 1` and
`M1_QUIT_AFTER=600`, both with one cabinet and with a second cabinet joining at frame 10. Statistics
reset on join so the second result reflects linked play rather than its boot pause. Repeated steady
windows stayed near 57.5 fps: frame-interval p95 was about 17.5-18.2 ms solo and 17.8-18.0 ms
joined, with no interval over 26 ms. Emulation p95 was about 1.8-2.2 ms solo and 3.6-3.8 ms joined,
well below the 17.38 ms game-frame budget. Aggregate CPU time was similar to the previous polling
loop, so the change improves deadline-based pacing without evidence of a CPU-time reduction.
Hidden-window measurements are useful for comparing scheduling, but do not predict every
display/GPU combination.

The on-demand host also serves solo VR, and its minute-based autosave initially called the
synchronous full save on the gameplay thread. Flushing NVRAM, EEPROM and settings could stall
both simulation and audio regardless of the renderer. Periodic saves now hand owned NVRAM and
EEPROM snapshots to the same background writer as the single-cabinet host. Settings are saved
when the menu closes and at explicit saves or exit, rather than rewritten every minute during play.
Explicit saves drain older background work before replacing the files, and shutdown joins the
writer. `make test-host-saver` checks submission while a writer is blocked, snapshot ownership,
pending-write coalescing, draining and shutdown. The ROM-backed split-screen checks also exercise
autosave persistence without a synchronous final save.

The picture scheduler had a separate drift bug: assigning each new deadline from the current
wake-up time accumulated scheduling delays. At 1x with antialiasing off, hidden-window runs
presented about 57.4 pictures/s for a 60 FPS selection and 112-113 pictures/s for 120 FPS, even
though game logic correctly remained near 57.52 Hz. Picture deadlines now advance from their
previous scheduled time, skipping expired slots after overload instead of issuing catch-up
renders. Both cabinets use the same picture-time snapshot after emulation. Deterministic
regressions cover repeated late wakes at 30/60/120 FPS, early forced redraws and missed slots.
Repeating the solo and joined runs produced steady-window rates of 59.9-60.0 and 120.0-120.1
presentations/s respectively; the first joined window includes transition overhead and is
excluded from that comparison. Performance reports now show presentations/s explicitly,
separately from game-frame throughput.

## VR's Android frame pacing

The Pixel 9a's 120 FPS setting is a target, not a measured frame rate. At 1x
with antialiasing off, the logged widescreen scene rendered at 662x384 and
was then scaled to the 2424x1080 window. Reducing the internal scale from 2x
helped, but at 1x most of the measured frame time was in scene preparation,
not the call to present the picture.

Build the opt-in APK with `tools/android/build.sh assembleVrDiagnostics`. Its
`frame phases` line reports average and peak wall times per pass for picture
preparation, composition, work before presenting, `SDL_RenderPresent`, and
game-thread waits. The `scene phases` line separates the 3D path, other
screen work, and time outside the screen update, including interpolation.
The 3D timing includes CPU preparation and submission; it is not GPU
execution time.

For Perfetto, enable `ftrace/print`, app tracing
(`atrace_apps: "recomp.vr1.android:game"`), and scheduler events in the
`linux.ftrace` data source. The `timing window` line records the window
duration and end time on Android's boot clock for alignment with the trace.
Use `M1 new picture submitted` to measure submission gaps, not display
scanout. The trace separates tile decoding, individual layer rebuilds, and
the render thread's wait for tile workers after it finishes its own jobs.
Rebuilds can overlap across threads. Within `M1 tile rebuild 1`, the
`M1 layer 1 tile drawing`, `M1 layer 1 span scan`, and `M1 HUD pinning`
slices distinguish the main costs.

CPU samples pointed to tile drawing and geometry preparation. Tile drawing
now skips masked runs and scans transparent padding in blocks. VR reuses
unchanged non-sky layers across game ticks, invalidating them when tile
graphics, scrolling, masks, the tile palette, or relevant display state
changes. A dirty transparent layer clears only its previous row spans.
The geometry path transforms and projects a triangle's duplicate vertex
once, with separate storage for clipping. Frustum clipping classifies
vertices inline and skips fully visible planes without recursion; crossings
retain the same intersection math. Rejected faces skip screen projection
unless a later face reuses their vertices. Unlit faces skip shading, and
interpolated faces only calculate the current-pose shade when they cannot
use a blend of the two endpoints.

With deferred projection, median submission rate rose from 46 to 49 new
pictures/s across the sampled runs, and median 3D time dropped from 6.46
to 6.14 ms per pass. The 37 pictures/s dips still recurred. In a separate
24-second trace at 1x, AA off, Vulkan, and a 120 FPS target, layer 1 finished
last in 10 of the 11 tile batches that took at least 8 ms. In those 10
rebuilds, median CPU time was 2.99 ms for HUD pinning, 1.67 ms for scanning
transparent spans, and 1.63 ms for drawing tiles. Across the trace, 162 of
1,118 submission gaps (14.5%) exceeded 30 ms, with a 95th-percentile gap
of about 35 ms. These are short gameplay samples, not controlled benchmarks.

HUD pinning now checks occupancy in eight-pixel runs, looks up artwork
groups only for occupied cells, and reuses the group buffer. It copies the
source only when a group needs to move. In a follow-up 24-second capture
at the same settings, 130 of 1,146 submission gaps (11.3%) exceeded 30 ms,
down from 14.5%. The 95th-percentile gap fell from 35.0 to 33.2 ms.
However, median HUD pinning CPU time rose from 1.02 to 1.35 ms across all
HUD slices. When layer 1 finished last in a batch of at least 8 ms, its
median HUD CPU time was 3.16 ms, versus 2.99 ms in the baseline. This pair
of live captures does not establish a HUD speedup or show that the code
change caused the improvement in submission gaps.

A second 24-second capture on the same updated build, with the player
repeating the same race segment, had 153 of 1,099
submission gaps (13.9%) over 30 ms, with a 95th-percentile gap of 34.5 ms.
Median HUD pinning CPU time was 1.61 ms overall and 2.75 ms in the 12 slow
batches where layer 1 finished last. The variation between captures on
the same build makes the first pacing improvement inconclusive. To isolate
the code change, alternate the baseline and updated builds using identical
recorded inputs and start each capture at the same in-game point.

For the controlled comparison, one diagnostics APK exposed both HUD paths
and fed them the same built-in VR script (not a recording of the player's
laps). The runs were ordered baseline, updated, updated, baseline, at 1x,
AA off, Vulkan, and a 120 FPS target. Perfetto measurements were restricted
to approximately emulated frames 3850-4850; one run's boundaries occurred
one frame later. A private `files/hud-benchmark` marker selects `baseline`
or `updated` on launch. An optional second token selects the FPS target
(`60` or `120`, default `120`). Removing the marker restores normal play.

| Run | Median HUD CPU time | Submission gaps over 30 ms | Submission gap p95 |
| --- | ---: | ---: | ---: |
| Baseline 1 | 1.784 ms | 85 / 865 (9.83%) | 33.27 ms |
| Updated 1 | 1.764 ms | 84 / 878 (9.57%) | 34.10 ms |
| Updated 2 | 1.752 ms | 85 / 899 (9.45%) | 33.05 ms |
| Baseline 2 | 1.663 ms | 103 / 879 (11.72%) | 34.76 ms |

Both updated runs had fewer long submission gaps, but neither beat both
baseline runs on HUD CPU time. The pacing difference was comparable to
the variation between the two baseline runs, so this test does not
establish a useful HUD speedup or a reliable pacing improvement.

The same diagnostics build then compared FPS targets with the updated HUD
path fixed. Runs were ordered 120, 60, 60, 120, at 1x, AA off, and Vulkan
on the 120 Hz display. Each measurement used approximately emulated frames
3850-4850. Both targets fell short of their requested picture rate.

| Target | New pictures/s | Submission gaps over 30 ms | Submission gap p95 |
| --- | ---: | ---: | ---: |
| 120, first run | 48.42 | 128 / 840 (15.24%) | 35.04 ms |
| 60, first run | 47.42 | 105 / 827 (12.70%) | 35.11 ms |
| 60, second run | 47.70 | 92 / 828 (11.11%) | 33.73 ms |
| 120, second run | 50.98 | 88 / 884 (9.95%) | 33.36 ms |

Pooling both runs per target, 60 FPS produced 47.56 new pictures/s versus
49.70 at 120 FPS. Gaps over 30 ms were 11.90% versus 12.53%, and the 95th
percentile was about 34.2 ms at both targets. The small change in long gaps
was within run-to-run variation, so lowering the target did not reliably
improve submission pacing in this segment.

The next trace measures what makes VR rebuild layer 1. In the Android
diagnostics build, `M1 layer 1 inv` appears inside actual rebuilds, not cache
checks. It counts distinct primary-map entries affected since the last rebuild
by map writes or changes to the graphics those entries reference. The two
counts can overlap; their union is the entry count. It separately flags a
split-window dependency on the paired map, scroll/control, active line scroll,
mask, full decode, palette, game mode, and cache layout or reset. A full decode
counts the whole primary map, not 4,096 individually changed entries. The counts
track map state, not visible pixels or the HUD groups that would have to move.

On the Pixel 9a, the fixed-input run at 1x, AA off, Vulkan, and a 120 FPS
target recorded 509 layer 1 rebuilds between emulated frames 3850 and 4850.
Every rebuild was triggered by direct writes to the primary map, with none
of the other invalidation flags set. The median was 8 entries out of 4,096;
the largest change covered 81.

| Distinct changed entries | All layer 1 rebuilds | Layer 1 rebuilds in tile batches taking at least 8 ms |
| --- | ---: | ---: |
| 1-8 | 401 | 13 |
| 9-32 | 99 | 7 |
| 33-128 | 9 | 0 |

Layer 1 finished last in all 20 slow batches, and even there the largest
change was only 18 entries. The app submitted 880 new pictures in 17.38 s
(50.65/s); 89 of 879 submission gaps exceeded 30 ms and the p95 was
32.18 ms. This was an invalidation measurement, not an optimization A/B.
It supports prototyping partial layer 1 updates for sparse map writes,
keeping full rebuilds as a fallback. The prototype must account for old and
new HUD group coverage: changing one entry can change how a whole group
is placed, so patching only the changed tile rectangles is not sufficient.

The first partial-update prototype expanded dirty bands to neighboring
occupied rows, but on this segment the expansion always exceeded its
half-layer budget. The revised prototype instead saves the ordered HUD
clear-and-move operations from a full rebuild. For direct map writes with
unchanged scroll, mask, palette, and layout, it draws the affected
eight-pixel bands into scratch space. It checks that every cell in those
bands still has the same occupancy and artwork group. If so, it replays the
saved operations from the fresh source pixels and updates only those row
spans. Replaying in order preserves overlaps between moved groups; a change
in group membership falls back to rebuilding the full layer.

The same diagnostics APK ran four scripted trials in partial, full, full,
partial order, at 1x, AA off, Vulkan, and a 120 FPS target. Measurements use
the boot-clock boundaries near emulated frames 3850-4850. Rebuild timings
are wall time, and picture gaps are app submissions, not panel scanout.

| Layer 1 path | New pictures/s | Submission gaps over 30 ms | Submission gap p95 | Median layer 1 rebuild |
| --- | ---: | ---: | ---: | ---: |
| Partial, first run | 66.65 | 21 / 1156 (1.82%) | 24.88 ms | 0.58 ms |
| Full, first run | 56.28 | 53 / 977 (5.42%) | 30.16 ms | 4.42 ms |
| Full, second run | 52.24 | 82 / 907 (9.04%) | 32.54 ms | 4.36 ms |
| Partial, second run | 65.34 | 23 / 1133 (2.03%) | 26.21 ms | 0.61 ms |

Pooling both runs, submissions rose from 54.26 to 65.99 new pictures/s
(22%), gaps over 30 ms fell from 7.17% to 1.92%, and the p95 fell from
31.62 to 25.55 ms. Tile worker batches taking at least 8 ms fell from 27 to
2. The partial path handled 991 of 1,023 layer 1 rebuilds, redrawing 2-6 of
48 bands; the other 32 changed group membership. At the time of this test
the prototype was diagnostics-only: `partial 120` selected it for the
scripted run and `partial-play` selected it for manual validation.

A 20-second manual-play trace on the Pixel 9a confirmed that the prototype
also ran with live inputs at 1x, AA off, Auto (GPU), and a 120 FPS target.
It handled 586 of 607 layer 1 rebuilds; the other 21 changed group
membership. Median layer 1 rebuild wall time was 0.50 ms. The app submitted
58.43 new pictures/s, with 33 of 1,157 submission gaps over 30 ms (2.85%)
and a p95 of 27.67 ms. This was not a matched A/B. Separately, the player
reported that the HUD looked good during this manual session.

Partial layer 1 updates are now the default for Virtua Racing on Android
and macOS, without a marker or a diagnostics build. Other platforms and
layers keep their existing paths. A full rebuild still handles changes to group
membership or global layer state. The diagnostics benchmark retains
`updated 120` as the full-rebuild control and `partial 120` as the
partial-update trial.

With partial HUD updates enabled, a fresh Pixel 9a Perfetto capture sampled
CPU stacks and scheduler activity during the same fixed-input Vulkan run
(1x, AA off, 120 FPS target, emulated frames 3850-4850). In that 17.37 s
window, the app submitted 1,159 new pictures, with 24 of 1,158 gaps over
30 ms. The render thread spent 11.55 s running and about 0.31 s runnable
but not running. Tile decode averaged 0.02 ms per call; picture preparation
averaged 9.30 ms per submission. This was a profiling run, not an A/B.

Of the render thread's 761 samples whose leaf mapped to the game's native
library, 285 were in `push_object` (including inlined work), 65 in
`record_quads`, and 24 in `sort_quads`. Within `push_object`, vertex
transforms, face rejection, and lighting stood out. Only 35 samples mapped
to the whole face setup region before the first vertex transform; that
region includes more than ROM reads, and some addresses had no line
information. The profile does not make a strong case for caching decoded
ROM data. A more promising experiment is reusing transformed vertices
within an eligible ROM-backed object, preserving face order and leaving
per-face lighting and effect callbacks unchanged.

The prototype used a 64-slot cache of exact model-space coordinate bits
and their transformed XYZ values, scoped to one ROM-backed object draw.
Projection, clipping, and face state still use separate point storage.
The prototype bypasses dynamic polygon RAM, point effects, and special
camera and eye-crossing paths.

Four Pixel 9a trials on one diagnostics APK compared `partial 120` with
`vertices 120` (partial HUD on in both), in off/on/on/off order. The
fixed-input Vulkan run used 1x, AA off, and the same measured emulated
frame interval. These are app submissions, not panel scanout.

| Vertex reuse | New pictures/s | Submission gaps over 30 ms | Submission gap p95 |
| --- | ---: | ---: | ---: |
| Off, first run | 63.26 | 29 / 1098 | 26.62 ms |
| On, first run | 60.91 | 28 / 1057 | 27.08 ms |
| On, second run | 68.02 | 22 / 1181 | 24.97 ms |
| Off, second run | 65.63 | 28 / 1138 | 26.37 ms |

Pooled throughput was 64.44 pictures/s without reuse and 64.46 with it.
Long gaps went from 2.55% to 2.23% and the p95 from 26.55 to 26.36 ms;
both differences were small relative to run-to-run variation. Median
picture preparation was 9.26 ms without reuse and 9.34 ms with it. This
prototype showed no reliable gain and is not enabled for ordinary play.

The `lighting 120` diagnostics run measured 16,863,226 lit faces in the
same scripted segment. The final clipper emitted no geometry for 10,179,956
of them (60.4%). For 9,991,604 faces (59.3% of all lit faces), the first
plane with any outside vertex rejected the entire face, so no clip
intersection was needed. These are counts of face visits, not unique faces.

The `early-clip 120` prototype runs that same classification before
lighting. It preserves texture and depth updates and face links, excludes
paths that need a colour callback or retain face colours, and passes the
classification on to the clipper for faces that survive. Four trials on
the same APK compared `partial 120` and `early-clip 120` in off/on/on/off
order. Partial HUD updates were on and vertex reuse was off in both.

| Early rejection | New pictures/s | Submission gaps over 30 ms | Submission gap p95 | Median picture preparation |
| --- | ---: | ---: | ---: | ---: |
| Off, first run | 62.03 | 18 / 1076 | 26.97 ms | 9.65 ms |
| On, first run | 67.35 | 12 / 1171 | 24.44 ms | 8.89 ms |
| On, second run | 66.56 | 22 / 1154 | 25.73 ms | 8.92 ms |
| Off, second run | 61.78 | 42 / 1072 | 27.62 ms | 9.60 ms |

Pooled throughput rose from 61.91 to 66.95 new pictures/s (+8.2%).
Median preparation fell from 9.63 to 8.90 ms, and the submission gap p95
fell from 27.21 to 24.92 ms. Gaps over 30 ms fell from 2.79% to 1.46%
when pooled, though the individual runs overlapped on that metric. During
validation, `early-clip-play` in the private `files/hud-benchmark` marker
enabled early rejection without scripted inputs or settings overrides.

A 20-second manual-play trace on the Pixel 9a, with early rejection
enabled at 1x, AA off, Auto (GPU), and a 120 FPS target, measured 65.36
new pictures/s and 9.06 ms median picture preparation. The 95th-percentile
submission gap was 25.41 ms, and 18 of 1,300 gaps exceeded 30 ms (1.38%).
This was a live sample, not a matched A/B. Separately, the player
reported no visible anomalies during the manual widescreen race.

Early face rejection became the default for Virtua Racing on Android and
macOS, without a marker or a diagnostics build. It was later generalized to
other games and platforms as described below. The diagnostics benchmark retains `partial 120` as
the early-rejection-off control and `early-clip 120` as the on trial.

With both optimizations on, three fixed-input Pixel 9a traces (1x, AA
off, Vulkan, 120 FPS target) covered 52.09 s across the measured
3850-4850 frame intervals. The app submitted 70.30 new pictures/s, with
61 of 3,659 submission gaps over 30 ms (1.67%) and a 24.79 ms p95.
For each within-run gap, the trace contained one complete picture
preparation slice. The phase medians below are separate and do not
necessarily add up to the median gap.

| Median time | Gaps at most 30 ms | Gaps over 30 ms |
| --- | ---: | ---: |
| Previous submission to preparation start | 4.47 ms | 18.81 ms |
| Picture preparation | 8.10 ms | 14.00 ms |
| Tile-worker wait within preparation | 0.00 ms | 2.54 ms |
| Preparation end to next submission | 0.87 ms | 1.29 ms |
| Render thread sleeping before preparation | 3.28 ms | 14.50 ms |

The largest difference was before preparation. The render thread was
mostly asleep in that extra time, not runnable and waiting for a core.
Preparation also took longer, including more CPU time and tile-worker
wait. The trace did not identify what the thread was waiting for before
preparation, and SurfaceFlinger did not expose a matching game-surface
timeline in these intervals. These are app submissions, not display
scanout. The next measurement should distinguish intentional pacing,
game-thread handoff, and renderer or GPU synchronization before changing
the pacing logic.

Two follow-up scripted traces added markers for present, pacing sleeps,
synchronous simulation, and the ahead-frame simulation and its handoff.
With both optimizations on, 41 of 2,296 submission gaps exceeded 30 ms
(1.79%); the p95 was 25.32 ms. Waiting for the ahead frame was the longest
marked pre-preparation phase in 38 of those 41 gaps. Median handoff time
was 14.54 ms in the long gaps versus 2.79 ms across all other gaps, including
those with no handoff. No long gap included an intervening present without
a new picture, and explicit pacing sleeps contributed a median of zero.

Among gaps with a matched handoff and worker slice, the ahead simulation
took a median of 14.95 ms wall time and 14.53 ms on CPU in the long gaps,
versus 5.58 ms wall and 5.49 ms on CPU in the other gaps. The worker began
about 0.71 ms before the handoff wait in both groups. The render thread was
waiting for a more expensive game frame, not primarily for the worker to
be scheduled. Picture preparation also rose from 8.99 to 14.04 ms in the
long gaps. The next profile should break down simulation CPU time in those
slow frames before changing pacing or thread scheduling.

### What the simulation worker does in slow frames

Two more fixed-input Pixel 9a traces put diagnostics-only markers around
the still-state copy, vblank display-list work, and end-of-frame capture.
There were 43 gaps over 30 ms out of 2,377 picture-submission gaps. For the
42 long gaps and 1,300 other gaps with a matched handoff and worker frame,
median simulation CPU time was 15.08 ms versus 5.58 ms. Intersecting each
marker with the worker's running intervals gave this breakdown:

| Worker phase (median CPU time) | Gaps at most 30 ms | Gaps over 30 ms |
| --- | ---: | ---: |
| Still-state copy | 0.21 ms | 0.40 ms |
| Vblank display-list work | 0.009 ms | 0.012 ms |
| End-of-frame capture | 0.21 ms | 0.24 ms |
| Outside those three phases | 5.11 ms | 14.27 ms |

The extra time was overwhelmingly outside the three marked phases, in the
part of the frame that includes scanline CPU execution and device stepping.
The first two traces did not yield app call stacks. A third run, targeting
the already-running game PID, yielded 13 worker samples across nine
matched long gaps and 437 across 432 other sampled frames. Four of the
13 long-gap samples included the MB86233 geometry processor's execution
loop. The samples also included main CPU memory access, audio, and I/O
work. Many stacks were incomplete, and the long-gap sample is too small
to identify which subsystem explains the extra CPU time.

#### Separating V60, TGP, sound, and I/O

The first per-phase timers read the thread CPU clock around every TGP sync.
There are thousands of syncs per frame; the timed builds submitted only
35.93–36.40 new pictures/s, so those captures were discarded for attribution.
The replacement uses monotonic elapsed time, emits one summary per frame,
and is active only for Virtua Racing in an Android diagnostics trace. It
still perturbs the run: 59.39–61.15 new pictures/s versus 67.59–69.30 in
the preceding two captures. This is a cross-run comparison, not a
controlled measurement of timer overhead.

All 62 gaps over 30 ms in the two replacement captures (out of 2,092
submission gaps) had a matched ahead frame, as did 1,120 shorter gaps.
The median worker time off CPU was 0.04 ms in the long gaps and below
0.01 ms in the shorter ones, so off-CPU time does not explain the typical
increase in these elapsed phase timings:

| Median time per matched worker frame | Gaps at most 30 ms | Gaps over 30 ms |
| --- | ---: | ---: |
| Worker on CPU (scheduler) | 6.38 ms | 10.01 ms |
| V60 path excluding nested TGP sync (elapsed) | 2.56 ms | 4.26 ms |
| TGP sync (elapsed) | 1.65 ms | 2.09 ms |
| Sound stepping (elapsed) | 1.43 ms | 2.15 ms |
| Timer, UART and I/O stepping (elapsed) | 0.25 ms | 0.37 ms |

The V60 path showed the largest increase in both runs. But among 387
emulated frame numbers with a matched handoff in both runs, just one
landed in a long gap both times, while 28 did so in only one run. All 387
pairs had identical emulated TGP cycle counts. Across the 28 pairs that
changed gap group, median elapsed time rose by 2.18 ms in the V60 path,
0.74 ms in sound, and 0.52 ms in TGP sync. The TGP did not execute more
emulated cycles in those pairs; this is not evidence that extra geometry
work caused the stutter. Capture CPU placement and frequencies in the
same handoff windows without the per-phase timers to check for a shared
host-side slowdown before selecting an optimization.

#### CPU placement and frequency during handoff stalls

The per-phase timers are now opt-in (`sim-timing 120`). The lighter
`early-clip 120` trace records the emulated frame number, allowing the
same worker frame to be compared across captures. Two runs that traced
every CPU frequency change dropped to 28.63 and 29.18 new pictures/s.
Do not use those runs to characterize ordinary stutter: the same APK
managed 64.05 with scheduler events alone and 63.40 when polling frequency
every 10 ms. The poll estimates the reported frequency over a slice; it
can miss short transitions.

| Worker metric | Scheduler only, short / long | 10 ms polling, short / long |
| --- | ---: | ---: |
| Matched gaps (long means over 30 ms) | 598 / 20 | 554 / 37 |
| Median on-CPU time | 5.63 / 13.26 ms | 5.70 / 13.23 ms |
| Share of worker CPU time on efficiency cores | 1.8% / 61.8% | 4.6% / 67.8% |
| Median frequency weighted by worker running time | not recorded | 1.65 / 1.17 GHz |

Of 400 emulated frames matched across both lighter runs, one was in a
long gap both times and 22 were in a long gap only once. In 16 of those
22 pairs the worker spent a greater share of its CPU time on efficiency
cores in the long-gap run. Its median on-CPU time rose by 8.67 ms across
those pairs. The renderer also slowed: in the polled run it generally
stayed on the mid cluster, but its reported median frequency during
picture preparation fell from 1.65 to 1.36 GHz in long gaps.

Core placement and lower reported frequency are associated with the
stalls, but not every long gap moved the worker to an efficiency core,
and the traces do not establish causality. A controlled next experiment
is to compare default scheduling against keeping only the simulation
worker off the efficiency cores on this Pixel, with scheduler-only
tracing. Compare the long-gap rate, picture throughput, and preparation
time so that a faster handoff is not mistaken for an overall gain if the
worker ends up competing with the renderer.

#### Keeping the simulation worker off the efficiency cores

The Android diagnostics-only `worker-4-7 120` benchmark uses the same
race and renderer settings as `early-clip 120` but restricts the ahead
simulation worker to available CPUs 4–7. On the Pixel 9a, these are the
mid and prime cores. Both treatment runs logged an effective mask of
`0xf0`; scheduler traces confirmed zero worker time on CPUs 0–3. The
renderer, tile workers, and ordinary gameplay scheduling were unchanged
by the setting.

Four scheduler-only captures ran in control, treatment, treatment,
control order, each over emulated frames 3850–4850:

| Metric | Default scheduling | Worker restricted to CPUs 4–7 |
| --- | ---: | ---: |
| New pictures submitted per second | 65.53 | 65.77 |
| Submission gaps over 30 ms | 55/2,274 (2.42%) | 20/2,283 (0.88%) |
| Submission gap p95 | 26.67 ms | 25.02 ms |
| Median picture preparation | 8.80 ms | 8.99 ms |
| Median matched handoff in remaining long gaps | 12.32 ms | 6.33 ms |
| Median picture preparation in remaining matched long gaps | 15.92 ms | 16.97 ms |

Both treatment runs had fewer long gaps (0.87–0.88%) than either
control (1.12–3.76%), though the controls varied considerably. This is
evidence that worker placement contributes to the stalls on this Pixel,
not evidence of a throughput gain. The residual long gaps had shorter
handoffs but still had expensive picture preparation. Keep the CPU mask
diagnostics-only: the numbering is device-specific, and these short
captures do not establish sustained thermal or battery impact.

#### What still makes picture preparation slow

Two more scripted traces kept the worker restriction and added
diagnostics-only markers for the 3D path, scene preparation, and SDL
composition. All 13 gaps over 30 ms (out of 2,381 submission gaps)
included a tile-worker batch. To separate the cost of having a batch
from the cost of a slow batch, compare the long gaps with both all
shorter gaps and the shorter gaps that also had a batch:

| Median time | Short gaps (2,368) | Short gaps with a batch (1,033) | Long gaps (13) |
| --- | ---: | ---: | ---: |
| Picture preparation, elapsed | 8.39 ms | 11.12 ms | 16.98 ms |
| Render thread on CPU during preparation | 7.08 ms | 8.22 ms | 12.18 ms |
| 3D path, render thread on CPU | 4.76 ms | 5.15 ms | 7.60 ms |
| Tile-worker wait, elapsed | 0.00 ms | 1.78 ms | 2.79 ms |
| SDL composition, elapsed | 0.46 ms | 0.61 ms | 1.10 ms |

The 3D path was the largest measured increase in render-thread CPU
time. It includes CPU geometry and GPU command preparation; it is not
a measurement of GPU execution. Median render-thread runnable delay
across preparation was only 0.17 ms in the long gaps. Tile waits also
grew, but layer 1 finished last in only one of the 13 long-gap batches.
Across the two earlier restricted-worker captures, layers 0 and 5
finished last in all 20 long-gap batches. There is no evidence here
that HUD layer 1 is the main remaining bottleneck.

The next profile should split the 3D path into object processing,
quad sorting/recording, and draw submission in the same gap groups,
before choosing another renderer change. The long-gap sample remains
small, so the phase timings prioritize investigation rather than
establishing a single cause.

#### Splitting the 3D preparation cost

Two further `worker-4-7 120` captures added markers for display-list
processing, quad sorting and recording, and draw submission. All 18 of
2,279 submission gaps over 30 ms included a tile-worker batch. The table
compares those gaps with the 1,031 shorter gaps that also had a batch.
Each value is median render-thread CPU time; nested sorting and recording
are subtracted from the display-list phase to avoid double counting.

| 3D phase | Short gaps with a batch | Gaps over 30 ms |
| --- | ---: | ---: |
| Total 3D preparation | 5.35 ms | 7.70 ms |
| Display-list processing, excluding sorting and recording | 2.88 ms | 4.04 ms |
| Quad recording | 1.70 ms | 2.45 ms |
| Quad sorting | 0.26 ms | 0.40 ms |
| Draw submission | 0.52 ms | 0.70 ms |

Display-list processing, which includes object transforms, lighting,
and clipping, grew the most in both captures. Recording was the
second-largest increase. Draw submission measures CPU-side work, not
GPU execution. The timings do not tell us whether slow pictures contain
more geometry or whether the same work takes longer. The next measurement
should count objects, visited faces, and emitted quads per picture to
separate those cases before changing the renderer.

#### Counting geometry per picture

Two more `worker-4-7 120` captures counted object requests, completed
face visits, and quads sent to the draw path. These counters ran only
in the traced Android benchmark and excluded probe passes. All 17 gaps
over 30 ms (out of 2,326) had a tile-worker batch; the comparison group
was the 1,029 shorter gaps that also had a batch.

| Median per picture | Short gaps with a batch | Gaps over 30 ms |
| --- | ---: | ---: |
| Object requests | 352 | 348 |
| Object face visits | 30,293 | 30,150 |
| Quads sent to the draw path | 6,711 | 7,709 |
| Display-list CPU time, excluding sorting and recording | 2.82 ms | 3.88 ms |
| Display-list CPU time divided by face visits | 93 ns | 128 ns |
| Quad recording CPU time | 1.74 ms | 2.66 ms |
| Quad recording CPU time divided by emitted quads | 275 ns | 351 ns |

No direct faces were processed in the matched interval. The long-gap
pictures did not visit more object faces, but emitted about 15% more
quads. The higher cost per face and per quad means counts alone do not
explain the slowdown. Matching 12 long-gap pictures to shorter ones
from the same emulated frame in the other run gave median paired
differences of zero object face visits and three emitted quads, but
0.82 ms more list processing and 0.72 ms more recording in the long
gaps. The interpolation fractions could differ. Only one of the 12
same-frame pairs matched every count; matching by counts instead of
frame number found two pairs. Neither comparison proves identical work.

#### Render-thread placement in the slow pictures

Intersecting the 3D preparation slices with scheduler running intervals
showed that **both pictures in all 12 same-frame pairs ran their entire
3D phase on the mid cluster (CPUs 4–6)**. The median paired increase of
2.04 ms of 3D CPU time was entirely on that cluster. All 17 long-gap
pictures ran their 3D phase on the mid cluster. Unlike the simulation
worker, the renderer was not doing this work on efficiency cores.

The geometry-count traces did not record frequencies. In the earlier
10 ms polling trace, restricting the comparison to pictures that had
a tile batch and ran all preparation CPU time on CPUs 4–6 still showed
a lower estimated median frequency in long gaps: 1.34 GHz across 36
long gaps versus 1.58 GHz across 409 shorter gaps. This is a separate
capture and cannot attribute the extra time in the 12 matched pairs.
Collect the geometry counts and coarse frequency polling together, with
clipping and span-work counters, to distinguish a lower clock rate from
more expensive work per face or quad.

#### Measuring geometry work and CPU frequency together

Two `worker-4-7 120` captures added counts for partial frustum-plane
crossings and generated spans, with CPU frequency polled every 10 ms.
There were 19 gaps over 30 ms out of 2,239. The table compares the
18 long and 961 shorter gaps that had a tile batch and ran all their
3D CPU time on CPUs 4–6.

| Median per picture | Short gaps | Gaps over 30 ms |
| --- | ---: | ---: |
| 3D CPU time | 5.50 ms | 7.77 ms |
| Reported frequency, weighted by 3D CPU time | 1.55 GHz | 1.25 GHz |
| Object faces visited | 30,293 | 30,459 |
| Partial frustum-plane crossings | 303 | 303 |
| Generated spans | 39,742 | 42,505 |
| Estimated quad-recording cycles per generated span | 73.5 | 73.2 |

Across 10 pairs from the same emulated frame in opposite runs, the
median long-minus-short difference was +1.65 ms of 3D CPU time and
-0.40 GHz of reported frequency. Eight of the ten long-gap pictures
had a lower frequency estimate. Median paired changes in work were
zero object faces, two partial crossings, and about 140 spans. Span
counts varied between runs; the pooled increase did not repeat in
both. Estimated cycles use reported frequency times scheduled CPU
time, not hardware cycle counters. Polling can miss transitions,
interpolation can differ between paired pictures, and the sample is
small. The evidence favors lower clocks over extra clipping or span
work as an explanation for these stalls; it does not prove that clock
changes caused them. A controlled test of an Android performance hint
is a better next experiment than another clipping or span rewrite.

#### Trying an Android render-thread performance hint

The diagnostics-only `render-hint 120` benchmark keeps the same worker
affinity as `worker-4-7 120` and adds an Android Performance Hint session
for the render thread alone. It uses an 8.33 ms target and reports
elapsed picture preparation, including tile waits but excluding present.
The session is optional in the diagnostics build (Android 13 or later
and device support are required), and the regular APK has no hint calls.

Four Pixel 9a trials ran in control, hint, hint, control order. Both
hint sessions reported successfully, and the logged thread IDs matched
the render thread in Perfetto. Each measured window covered emulated
frames 3850–4850 with 10 ms frequency polling.

| Metric | No hint | Render-thread hint |
| --- | ---: | ---: |
| New pictures submitted per second | 66.25 | 83.91 |
| Submission gaps over 30 ms | 11/2,299 (0.48%) | 2/2,906 (0.07%) |
| Submission gap p95 | 24.95 ms | 21.64 ms |
| Median picture preparation | 8.99 ms | 5.66 ms |
| Median 3D CPU time | 4.95 ms | 2.91 ms |
| Median reported frequency during 3D CPU work | 1.80 GHz | 2.29 GHz |

Both hint runs exceeded 83 new pictures/s, while neither control reached
67. The long-gap counts are small, but the throughput and preparation
improvements repeated. Higher reported frequency accompanied the gain;
the polling does not isolate frequency from other scheduler changes.
The result applies with the worker restriction in place. These short
runs do not establish sustained throughput, thermals, or battery cost.
Before enabling the hint for ordinary play, repeat the comparison over
longer sessions with default worker scheduling and monitor thermals and
power where the device exposes reliable readings.

#### Repeating the hint test with default worker scheduling

The diagnostics-only `sustained-base 120` and `sustained-hint 120` modes
leave the simulation worker on Android's default scheduler. The second
mode adds the same 8.33 ms render-thread hint. Four Pixel 9a trials ran
in control, hint, hint, control order. Each script ran from boot to
emulated frame 13850. Race-state markers identified matching active
windows (frames 3850–7820 and 9058–13220), totaling about 141 seconds
per trial. Menus, results, and attract footage were excluded, and gaps
were counted only within a race. Perfetto captured app markers without
scheduler or frequency polling. Both hint sessions reported
successfully on the traced render thread. A spot check in the second
trial of each arm confirmed the simulation worker could run on CPUs 0–7.

| Metric across both active race windows | No hint | Render-thread hint |
| --- | ---: | ---: |
| New pictures submitted per second | 63.69 | 84.24 |
| Submission gaps over 30 ms | 509/18,004 (2.83%) | 78/23,783 (0.33%) |
| Submission gap p95 | 27.42 ms | 22.07 ms |
| Median picture preparation | 9.04 ms | 5.66 ms |

Both hint runs (81.91 and 86.57 pictures/s) beat both controls (62.94
and 64.45). The gain persisted in the final half of the second race:
87.27 vs. 66.94 pictures/s and 5.45 vs. 8.64 ms median preparation.
Submissions measure app output, not panel scanout.

The phone remained externally powered. Android thermal status stayed at
0 in all samples. Starting battery temperatures varied from 28.7 to
33.2 °C across runs; peak reported skin temperature was 31.0 and
33.6 °C in the controls, and 34.3 and 34.8 °C with the hint. The small
number of runs, unequal starting temperatures, and short cooldowns
prevent a clean estimate of the hint's thermal cost. The battery current
sensor does not isolate app power while charging, so this test does not
establish a battery-life cost. At this stage the hint remained
diagnostics-only pending an explicit decision about the trade-off.

A USB-staged battery pilot captured both scripted control races, but did
not produce a valid battery baseline. Android's battery history did not
record an unplug event during the race windows. Perfetto's charge counter
stayed fixed and current samples hovered around zero. A lost ADB
connection alone does not prove the phone is off external power. Before
comparing hint and control on battery, verify the power-source state
during the measured windows and confirm that the charge counter tracks
discharge.

A follow-up USB-only preflight verified both checks without launching
the game. Android battery history recorded the transition to
`discharging` and the later USB reconnection. During 74 seconds of
unplugged Perfetto samples, the charge counter dropped from 4,002.5 to
4,000.0 mAh and all 75 current readings were negative. This validates
the capture method, not the hint's battery cost.

#### Measuring battery use in unplugged race runs

The four-run control, hint, hint, control comparison was repeated with
the phone unplugged during both measured race windows. Each trial used
the same 120 FPS fixed-input script, default worker scheduling, and two
matched race windows totaling about 141 seconds. Android battery history
recorded unplugging before the first race and reconnection after the
second in every trial; Perfetto captured charge and current at one-second
intervals. Both hint sessions reported successfully to the render thread.

| Metric across the two race windows | No hint | Render-thread hint |
| --- | ---: | ---: |
| New pictures submitted per second | 65.45 | 86.00 |
| Submission gaps over 30 ms | 395/18,505 (2.13%) | 71/24,290 (0.29%) |
| Median picture preparation, per-run range | 8.68–9.16 ms | 5.30–5.76 ms |
| Charge-counter decrease per active minute | 9.01 mAh | 13.30 mAh |
| Mean battery current while racing | 537 mA discharge | 818 mA discharge |

Both hint runs outperformed both controls (82.32–91.05 vs.
64.41–66.51 pictures/s). At the matched 28.8 °C starting battery
temperature of the second pair, the hint run drew about 56% more charge
per active minute than its control. Across all four runs the charge
rate was about 48% higher with the hint; mean current was about 52%
higher. The charge-counter resolution is 2.5 mAh, and the number of
trials is small. These readings measure whole-device drain during the
script, not power attributable to the hint alone.

Battery temperatures measured at setup and USB reconnection were
27.5–28.8 °C and 28.9–29.9 °C in the controls, and 28.8–28.9 °C and
31.1–31.3 °C with the hint. Thermal status was 0 at the connected
checks; temperature and thermal status were not sampled continuously
while unplugged. This experiment establishes a repeatable performance
gain alongside a material increase in whole-device drain, but not a
long-session thermal limit or battery-life estimate. The hint therefore
remains diagnostics-only pending an explicit decision about that
performance-versus-battery trade-off.

#### Capping the hinted run at 60 FPS

To check whether limiting output to 60 FPS would reduce the hint's
power cost, two more unplugged trials used the same sustained race
script with both the app cap and Performance Hint target set to 60 FPS
(16.67 ms). The render-thread hint remained enabled and worker
scheduling remained at its default. Android battery history verified
discharge throughout both race windows.

| Metric across the two race windows | 120 FPS cap and hint | 60 FPS cap and hint |
| --- | ---: | ---: |
| New pictures submitted per second | 86.00 | 60.2 |
| Submission gaps over 30 ms | 0.29% | 2.25% |
| Median picture preparation, per-run range | 5.30–5.76 ms | 8.01–8.15 ms |
| Charge-counter decrease per active minute | 13.30 mAh | 10.08 mAh |
| Mean battery current while racing | 818 mA discharge | 626 mA discharge |

The 60 FPS configuration used about 24% less charge per active minute
than the 120 FPS hinted runs, but it gave up about 30% of submitted
pictures per second and its rate of gaps over 30 ms was similar to the
no-hint 120 FPS control (2.25% vs. 2.13%). It did not fully erase the
power difference from that control: the measured rates were 10.08 vs.
9.01 mAh/min. This comparison changes both the app cap and the hint
target, and has only two trials per setting; it does not isolate the
effect of either setting or quantify app-only power. The 60 FPS cap
reduces, but does not remove, the battery trade-off. Battery temperature
was 27.1 and 26.6 °C at setup and 29.6 and 28.6 °C at USB reconnection;
thermal status was 0 at the connected checks but was not sampled
continuously while unplugged. The regular APK's defaults were unchanged
at the time of this comparison.

#### Enabling the hint for Android VR

After these measurements, the user asked to always use the hint. The
regular Android build now attempts a Performance Hint session for VR's
render thread on Android 13 or later, using the player's selected 30,
60, or 120 FPS target and updating the session if that setting changes.
Each picture's preparation duration is reported. The same Android hint is
now attempted by all four game packages; other operating systems are
unaffected. Its performance and battery effects for the other games have
not been measured. If the OS or device cannot create a session,
the game logs that it is continuing without the hint; a reporting error
is logged and disables that session.

#### SWA tile-layer reuse on Android

An Android SWA gameplay trace showed tile-worker batches averaging 9.91 ms
and 3D preparation averaging 6.81 ms. All seven prepared tile layers
rebuilt 1,741 times in that capture. SWA now reuses a layer across game
frames when its tile, palette, layout and side-treatment state are unchanged.
The cockpit's wide-cockpit option is included in that state; its cockpit
visibility test also depends on the tracked tile map and scroll state.

An initial version still rebuilt the cockpit each frame. In a separate,
unmatched gameplay capture, the other layers rebuilt less often, but the
tile-worker batches still averaged 10.24 ms. The user reported that the
subsequent version, which also reuses the cockpit layer, looked correct in
manual play but performance felt about the same, with some places around
15 FPS. A gameplay trace of that final version is still needed; these
different manual runs do not establish a controlled speedup.

With LOD On and Draw distance Arcade, the user reported an improvement but
still saw FPS in the 20s. In a subsequent phone trace at 1x, a sustained
37-second interval contained 952 picture preparations averaging 27.26 ms.
There were 555 tile-worker batches averaging 11.79 ms and 540 cockpit-layer
rebuilds averaging 10.66 ms. The interval also had 952 above-HUD overlay
passes; the below-HUD GPU submission averaged 7.66 ms, while display-list
walks averaged 0.47 ms. These timings overlap and must not be added as
independent costs. Above-HUD objects force whole-picture rendering rather
than direct GPU composition, including a GPU-to-CPU picture path. The trace
does not count objects or establish which change would improve FPS.

SWA's parts path now draws the above-HUD pass into a separate transparent
image, masks it with the same bright-HUD rule, and composites it after the
HUD. The main 3D can therefore remain on the GPU. An overlay containing
shadows falls back to the whole picture because their blending may depend
on the underlying scene; other games keep their existing fallback.

The cockpit-side continuation also caches its generated sides. Its inputs
are the edge and the column 12 pixels in on each side, plus the dimensions;
changes elsewhere can rebuild the cockpit layer without repeating the
costly continuation. Only sides the continuation actually drew are copied
back, so an unchanged input with no continuation preserves the new layer.
The cache retains the four most recently used input pairs, comparing their
dimensions and edge columns exactly before reuse.

In a subsequent manual phone replay with both changes, LOD On and Arcade
distance, the user reported better performance and correct appearance.
The trace recorded 1,830 continuation reuses and 59 builds, with cockpit
layer rebuilds averaging 2.30 ms across the capture. The log showed windows
around 49–63 shown FPS in the sampled gameplay. The previous run's slow
windows were around 24–26 FPS, but the manually played runs were not
identical, so those numbers are not a controlled comparison.

Layer 6 was then instrumented during another manual replay at 1x, LOD On
and Arcade distance. Of 1,605 rebuilds, 1,598 were caused only by the
shared tile-palette revision; 1,536 rebuilds occurred while the layer was
disabled. In those disabled rebuilds, tile drawing averaged 0.011 ms, but
the side-processing section averaged 3.85 ms: it checks the empty backdrop
for a dominant colour. SWA's disabled layer 6 now ignores palette-only
changes; enable transitions, tile state, mode and layout changes still
invalidate it, and an enabled layer uses the current palette.

In another manual replay with this change, the user reported correct
background and HUD appearance and performance about the same. Layer 6
rebuilt 88 times for 7,492 prepared pictures, versus 1,605 for 6,854 in
the preceding trace. The runs were not identical, so this confirms fewer
rebuilds in the sampled play, not a controlled FPS improvement.

The separate above-HUD overlay was then profiled by phase on the phone.
Across 4,042 overlay passes, masking averaged 1.56 ms, clearing 0.07 ms,
and drawing 0.02 ms; the separate texture upload averaged 0.23 ms.
Masking is part of the overlay preparation time, so these measurements
must not be added to that parent timing. The parts path now masks only
the union of clipped viewports containing overlay quads. It still clears
and uploads the full overlay, including when nothing is drawn, to avoid
leaving stale pixels. Shadow-dependent overlays retain the whole-picture
fallback.

In a subsequent manual replay, masking averaged 0.53 ms over 4,604 passes.
The user reported better performance and that the radar and HUD looked
correct. The manually played runs were not identical, so this is not a
controlled FPS or timing comparison.

In that optimized overlay trace, 74 of 6,955 picture preparations exceeded
16.67 ms; 72 contained a tile-worker batch. Of the 35 tile batches on the
picture thread longer than 10 ms, 34 contained a cockpit-side build, and
the longest batch took 20.17 ms with 17.91 ms in that build. These are
nested wall times, not additive costs. The trace also recorded 584
game-thread handoffs over 10 ms; all overlapped an ahead-simulation
slice, and 565 overlapped for at least 90% of the wait. Among the 579
whose ahead simulation had already started when the wait began, 49 had a
frame-capture slice over 5 ms, so the remaining simulation work needs
further breakdown. The capture has no scheduler events; it cannot tell
how much of these wall-time spikes is CPU work versus descheduling.

A later scheduler trace with detailed simulation instrumentation recorded
287 ahead-simulation slices over 10 ms, averaging 11.46 ms wall time and
11.25 ms scheduled on CPU. Within those slices, sampled V60 time excluding
TGP averaged 5.00 ms, TGP 2.30 ms and sound 3.18 ms. These are wall-time
samples, not exclusive CPU measurements; the thousands of TGP timing
calls per frame add overhead, so these numbers do not establish normal
gameplay costs or a controlled optimization result. That detailed SWA
instrumentation was removed after the capture.

An initial per-side cockpit cache did not help that replay: all 72 observed
rebuilds changed both sides. A following input-fingerprint trace found five
distinct edge-input pairs across 88 rebuilds, suggesting recent states recur.
The final four-entry cache matches the actual inputs, not fingerprints.
In another unmatched replay it built 11 times and reused 1,245 times,
versus 88 builds and 1,120 reuses in the fingerprint replay. The user
reported correct cockpit appearance and performance about the same. These
different runs do not establish a controlled FPS improvement.

A later 90-second Android `simpleperf` CPU sample, during gameplay at 2x,
AA off and 60 FPS interpolated, contained 10,803 samples with none lost.
The picture thread accounted for 50.6% of the samples. On that thread,
8.0% were in a hash-table insertion called by backdrop-side colour counting;
these are sampled CPU shares, not frame-time savings. The side check now
tests the same 99% threshold without a hash table, using a majority-vote
fallback when the first pixel is not the qualifying colour. This changes
neither the threshold nor the side-fill decisions. After installation, the
user reported that graphics looked correct and performance felt about the
same. Recent diagnostic windows showed 42–51 shown FPS in the new session
and 39–45 in the earlier sample; these manual runs are not controlled, so
the difference does not establish an FPS improvement.

A fresh 90-second sample of that build at 2x recorded 11,053 CPU samples
with none lost. On the picture thread, 12.1% were in quad recording; the
largest single sampled instruction copied a full vertex into the CPU
fallback recording. Recording now keeps only the projected coordinates and
depth needed by CPU replay, grouped by quad; fallback reconstructs the
points before rasterization. A nonvisual test covers multiple batches,
replay order and viewport restoration, including a failed GPU recording.

An intermediate compact-vertex build still showed substantial individual
vertex append overhead, so the final build batches the four vertices. In a
separate 90-second sample it recorded 11,122 samples with none lost, with
11.3% of picture-thread samples in quad recording. The user reported correct
graphics and performance about the same for both builds. These were manual,
unmatched runs; the sample shares do not establish a frame-time or FPS gain.

#### Wing War tile-layer reuse on Android

At 2x, AA off and 60 FPS interpolated, Wing War gameplay windows showed
roughly 31–33 pictures per second, with about 10–11 ms in the 3D path and
8–9 ms in other screen work per pass. A subsequent 60-second CPU sample
contained 7,412 samples with none lost; tile drawing accounted for 9.7% of
all samples, and span scanning also appeared prominently. These CPU shares
are not frame-time savings.

In wide scenes Wing War now reuses unchanged non-starfield tile layers across
game frames, using the existing tile, palette, mode and layout revisions.
Layers 4 and 5 retain per-frame rebuilding because the starfield repetition
check has additional map inputs; narrow screens also retain the existing
path. `--wingwar-tile-layer-reuse` checks invalidation and these fallbacks
without inspecting rendered pixels. After installation, the user reported
correct graphics and performance about the same. Some new gameplay windows
showed 38–42 pictures per second and 5–6 ms of other screen work, but these
unmatched play sessions do not establish an FPS improvement.

At 30 FPS, an Android Wing War trace showed the whole-frame path submitting
and reading back GPU 3D during each board frame: 82 frame captures averaged
89 ms, including 62 ms in 3D submission. A CPU-only comparison also fell
behind. Wing War on Android now captures non-interpolated frames in GPU
parts when the shared 3D target and GPU composition are available; the
board-frame capture and two-tick display cadence are unchanged. Above-HUD
frames requiring whole-frame rendering and unavailable or failed GPU paths
retain the existing fallback. The `--wingwar-arcade-parts` nonvisual test
covers capture state, direct-target submission and the whole-frame fallback.
In an unmatched 2x Auto GPU run, recent gameplay windows showed 28–29
pictures per second without sound dropouts; the user reported much better
performance and correct gameplay and pause/menu graphics. CPU rendering
and other devices may still be slower.

The user then reported severe slowdowns in attract mode at 30 FPS. A 40-second
trace there showed no above-HUD overlay passes and cheap GPU submission
(0.77 ms), but in the heaviest scenes each board-frame capture averaged
20–23 ms, about 15 ms of it in the CPU display-list walk. With every board
frame drawn, about 60 a second, the work exceeded real time; synchronous
simulation passes reached 210 ms, and the log showed 6–10 pictures per second
with hundreds of sound dropouts. At 30 FPS only the last board frame of a pass
that reaches the next two-tick picture can be shown, so on Android Wing War
without smooth motion the other frames are no longer drawn. Their list uploads
are made at the next vblank by `tgp_scan`, as with smooth motion and MAME's
frame skipping. In this mode `frame_quads()` reports the list's object count
on every frame, drawn or skipped, as smooth motion does, so scene-change holds
compare like with like; the shown picture is always a drawn frame. The
`--wingwar-arcade-parts` test checks that a skipped frame is not drawn, that
its uploads still land, and the object count, without inspecting pixels.

Both 30 FPS changes, GPU-part capture and skipping frames that cannot be
shown, were then enabled for every game on Android rather than Wing War
alone; the 3D renderer's failure check now also runs after each 30 FPS
frame in every game. SWA's above-HUD radar uses its separate overlay part;
other games' above-HUD frames and unavailable GPU paths keep the whole-frame
fallback. Tile changes accumulate until the next draw, as with smooth motion,
so skipped frames lose none. Other platforms are unchanged.

#### Where Wing War's picture time goes on Android

Profiles on the Mac tested whether emulation was the limit. The emulated chips (TGP, sound
CPUs and chips, I/O) took 0.1–8.5% of samples per game. A Wing War replay ran 40,896 frames in
52 s, under 1.3 ms per frame for all emulation, so a TGP HLE was not pursued. In representative
runs (1x, 60 FPS, GPU parts), the native 3D display-list walk was the largest renderer cost:
58% in Wing War and 37% in VR. Tile layers were 7–17%.

On a Pixel 9a (2x, AA off, Vulkan, 60 FPS), 60-second simpleperf captures of manual Wing War
play (999 Hz, DWARF stacks) put about 55% of process samples on the render thread. Each shown
picture does one walk, `render_parts` → `screen_update` → `tgp_render` → `push_object`, with no
duplicate walk. Picture preparation was 13–25 ms against about 6 ms of game simulation.

Two exact changes followed:
- `sort_quads` now reads each quad's depth key and foreground flag once into a compact array.
  It builds all four radix histograms in one sweep and skips a pass when every key shares that
  byte. The stable order is unchanged.
- `record_quads` now records a wireframe line's same-row pixel run as one span instead of one
  span per pixel. The shaders fill spans inclusively and apply `G3_CHECKER` per pixel, so a moiré
  line still covers every other pixel.

Render-thread CPU per shown picture, before → after (the second play session's scene was heavier):

| Function | Before | After |
| --- | ---: | ---: |
| `sort_quads` | 1.00 ms | 0.51 ms |
| `record_quads` | 2.30 ms | 2.52 ms |
| `push_object` | 5.14 ms | 5.41 ms |

The span merge saved little in this play. The remaining walk cost is spread across transform,
back-face, lighting and clipping lines with no single hotspot. The `rec_point` snapshot (the CPU
fallback's copy) is where the scattered point reads first miss. The tests
`--gpu-replay-geometry` (a line's spans against the CPU's pixels) and the sort-order check in
`copy_bounds_and_sort` cover these changes without inspecting rendered output.

#### Splitting the walk across threads (tried, removed)

A parallel walk was tried next. Each display-list object was deferred with a copy of its view
state, the objects were drawn into per-chunk arenas on the drawing threads, and the results were
copied back in list order. The zmode 0 z each object inherits from the one before was patched in
during that copy. A test compared every bit of the parallel output with the serial walk's, and
the two matched. A Mac Wing War run had about 2–3 flushes per picture, with 180–600 objects each.

It did not help on the Pixel 9a. The first version gave each thread an equal fixed share. A
60-second profile of play dropped from about 43 to about 24 pictures shown per second. The render
thread's CPU fell from about 37 s to 28 s, but the six drawing threads went from about 17 s to
70 s. The phone's small in-order cores were several times slower at this float-heavy walk, and
the big core waited for them. In unprofiled attract-mode runs, the same heavy scene ran at
21 shown/s (38 ms a picture) parallel and 26–28 shown/s (30 ms) serial.

With smaller chunks handed to whichever thread was free, the heavy scene ran at 29–31 shown/s
(29 ms). That was within run-to-run noise of serial, while keeping six cores busy, so the
parallel walk was removed.

#### Compiler flags and the render thread's core

The Android library is built with `-O2`. Wing War builds with `-O3` and ThinLTO, and then with
`-march=armv8.2-a` added, were compared in alternating unprofiled attract-mode runs on the
Pixel 9a. All three averaged 49–50 shown/s, and the heaviest five seconds ran at about 30 shown/s
and 28 ms. That was within run-to-run noise, so `-O2` was kept.

Sampling the render thread's core twice a second showed it on the X4 (core 7, 3.1 GHz) about 70%
of the time, and on the 2.6 GHz A720 cores the rest. It never ran on the little cores. The app
can't be pinned from outside (`taskset` is denied), so the host now pins its own render thread
to the cores with the highest `cpuinfo_max_freq`. It does nothing when every core is as fast.
Two runs each, alternating:

| Render thread | Mean shown/s | Mean picture | Below-58 seconds | Heaviest 5 s |
| --- | ---: | ---: | ---: | ---: |
| Scheduler's choice | 49.3 | 15.8 ms | 17.6 ms | 28.9 ms |
| Pinned to the X4 | 51.7 | 14.6 ms | 16.2 ms | 28.0 ms |

Diagnostics builds skip the pin when the app's storage has a `no-pin-render` file.
The experimental Android multiplayer host uses the same pinning policy; its
performance impact has not yet been measured.

#### Recording the heavy scene for the GPU

The heaviest attract-mode pictures have 40,000–49,000 quads from about 100 models. A typical
picture has 17,000–20,000. An 18-second simpleperf profile of the render thread across the heavy
scene found these costs:

- `record_quads`, which hands the sorted quads to the GPU, was the largest single function at
  21.5% self time. `push_object`'s walk came next at 16.7%.
- Nearly half of `record_quads`' samples were on copying each quad's four points into a snapshot.
  These reads follow depth order, so they miss the cache.
- The 3D picture's other work, such as `draw_tiles`, `parts_composite`, `prepare_layers`, the
  backdrop and `gpu3d_end`, was about 14% in total, split into pieces of 1.5–3.5%.

The snapshot existed so that the CPU could redraw the picture if the GPU failed, or for a check
picture, after the next batch had reused the quad and point buffers. Two changes cut the recording
time:

- **Prefetching.** `record_quads` prefetches the quads and points a few entries ahead.
- **No snapshot.** While a picture is being recorded for the GPU, each batch keeps its storage
  until `gpu3d_end`, and the replay reads the original quads and points. Both buffers have a fixed
  size and are never reallocated, so the pointers stay valid.

The CPU can't simply run `tgp_render` again instead of keeping a snapshot. Its object hooks keep
state, such as head detection and outfit tone statistics.

The phone runs alternated the builds. Recording time per picture, by window:

| Build | Heavy window | Lighter window |
| --- | ---: | ---: |
| Before | 5.84 / 6.37 ms | 1.73 / 1.61 ms |
| Prefetching | 5.27 / 4.88 ms | 1.31 / 1.33 ms |

A second pair of runs compared prefetching alone against prefetching with no snapshot:

| Build | Heaviest window | Another window |
| --- | ---: | ---: |
| Prefetching | 3.62 / 3.65 ms | 1.73 / 1.76 ms |
| No snapshot | 2.85 / 2.87 ms | 1.38 / 1.38 ms |

Every run reported 0 differences. Frame rate and picture time stayed within run-to-run noise
(heavy seconds at 26–27 ms), so the saving didn't show up in the frame rate.

The GPU can't also take over transforming and lighting the points. The CPU still needs every
transformed point for back-face culling, the depth-sort key and clipping. The GPU's float
division also doesn't round exactly like the CPU's, so the pictures would no longer match.

Preparing the recording in storage order was tried and rejected. The idea was to read each
batch's points in the order they're stored, where a model's quads and points sit together, and
then record in depth order from a small entry per quad. The output matched: 0 differences over
more than 300 checked pictures per scale on macOS, and 0 differences on the phone. But
preparing every quad first cost more than the scattered depth-order reads it saved. Four
alternating phone runs per build, recording time per picture:

| Build | Heaviest window | Lighter windows |
| --- | ---: | ---: |
| Depth order (kept) | 3.41 ms | 0.94 ms |
| Storage order first | 3.83 ms | 1.14 ms |

Frame rate and picture time didn't change.

#### Drawing the 2D layers while the 3D is walked

In the heavy scene each picture spent about 7 ms in screen work outside the 3D. A 20 s profile
showed that most of it was the render thread waiting for the worker pool. Most of that work was
rebuilding the changed tile layers (`prepare_layers`: drawing them, finding curtains), about
5 ms of worker CPU per heavy picture. The 3D walk itself runs on the render thread alone, and the
pool sits idle during it.

The walk reads only the game's memory. It adds nothing to the GPU's list of parts before
`gpu3d_end`. The layers, their images and the parts below the 3D don't depend on it either. So
in parts mode, with the 3D recorded for the GPU, `screen_update` hands the whole 2D side to a
thread of its own (`side_job` in `parallel.h`). That covers rebuilding the layers, the backdrop
and sides, the middle layers' composite and the HUD's composite. The render thread walks the 3D
at the same time and waits for the 2D before `gpu3d_end`. The 2D still splits its rows over the
pool as before.

Moving only the drawing and compositing, with the layers rebuilt before the walk, saved about
0.3 ms and changed nothing measurable. Moving the rebuild as well cut the heavy scene's other
screen work from about 7.3 ms to 3.1 ms per picture. On title and menu screens there's almost
no 3D to hide behind, and the handover cost about 0.5 ms a picture. So the 2D goes beside the
walk only when the last picture's walk took at least 1.5 ms. `M1_NO_LAYER_OVERLAP` turns it
off.

Alternating 70 s attract-mode runs on the phone at 2x (one baseline run was cut short and is
left out):

| Build | Mean shown/s | Mean picture | Worst second | Seconds at 24 ms or more |
| --- | ---: | ---: | ---: | --- |
| Before (3 runs) | 51.8 | 14.6 ms | 30–31 shown/s | in every run |
| 2D beside the walk (4 runs) | 52.7 | 13.9 ms | 36–42 shown/s | none |

Every run checked the GPU's 3D against the CPU's with 0 differences. On macOS, with every 7th
picture checked, Wing War at 1x and 2x, VR and SWA also had 0 differences.

#### Starting the next game frame mid-picture

The host already ran the next game frame on a thread of its own, but only during
`SDL_RenderPresent`. Present takes about 1.3 ms on the phone and a heavy-scene game frame about
7 ms, so the render thread waited 3–4.6 ms per pass for that frame after every present.

The game frame can't simply run beside the whole picture. The 3D walk reads the palette, the
TGP and polygon RAM uploaded at vblank, the light parameters and the game's own RAM through its
hooks. The 2D layers read the tile RAM. Copying all of that for every game was too large a
first step. What can overlap is the end of the picture. Once the walk and the 2D are done,
nothing else reads the game's state: the GPU's submission, the edge pass, the parts' change
bands and the GPU composition all work on the picture's own buffers.

So in parts mode, the host reads the next frame's inputs before the picture. It also sets
`model1::machine_free`. `screen_update` calls that as soon as the walk, the 2D and the HUD's
composite are done (for SWA, after the above-HUD pass). Pictures with objects above the HUD in
the other games are drawn whole and don't qualify. Before the call, the HUD's composite moves
ahead of `gpu3d_end` (its place in the list of parts is unchanged). `render_smooth`'s own
bookkeeping also runs first, because the frame's start reads it (`keep_still`) or writes it
(`m_render_done`). A frame with no 3D, which the frame's end normally draws on the game's
thread, is drawn afterwards on the render thread (`finish_capture`). This is skipped for
pictures checked against the CPU's, input recording, the HUD benchmark and `M1_CAPTURE`.
`M1_NO_EARLY_FRAME` turns it off. On the Mac, at 120 passes a second and 60 pictures a second,
about half of the game frames started mid-picture.

Two pairs of 70 s attract-mode runs on the phone at 2x, in opposite order:

| Build | Mean shown/s | Mean picture | Worst heavy-scene second | Game-thread wait |
| --- | ---: | ---: | --- | ---: |
| Present only (2 runs) | 51.6, 52.7 | 14.1, 13.8 ms | 36, 39 shown/s | 3.6, 3.5 ms |
| Mid-picture start (2 runs) | 55.7, 54.9 | 12.5, 12.8 ms | 46, 42 shown/s | 2.5, 2.7 ms |

Every run checked the GPU's 3D against the CPU's with 0 differences. On macOS, with every 7th
picture checked, Wing War at 1x and 2x, VR and SWA had 0 differences, also with
`M1_NO_GAME_THREAD`. Starting the frame before the walk would hide the rest of the game
frame. That would need the state above double-buffered for each game, including each game's
hook state (SWA's per-frame object lists, VR's scenery).

### Making the boards' simulation cheaper

A phone profile of Wing War's game thread put the sound board at 16% (the 68000 6.6%, the
MultiPCMs 5.2%, the YM 2.8%) and the I/O board's Z80 at 10%. A temporary histogram of the
68000's program counter showed where its time went:

- Wing War and SWA spend about 80% of their instructions in two scans of 28 voice slots
  (`btst #0,(0,A4); beq.w next; … next: adda.l #stride,A4; dbra D4,head`). The main loop runs
  them between reads of the YM's status, and nearly all the slots are empty.
- VR spends 94% in a spin on the YM's timer A
  (`movea.l #$d00001,A0; move.b (A0),D0; lsr.w #1,D0; bcc.s`).

These loops can be counted off instead of run, and the 68000 ends the slice exactly where it
would have been. Within a slice (about one scanline) nothing outside the 68000 changes:

- The chips run after the 68000, so the YM's status is frozen.
- The UART's byte arrives before the slice.
- Musashi only takes an interrupt when the slice starts, when SR changes, or when
  `m68k_set_irq` is called (only at the start of `run` and on the UART's data read).

`m1audio::find_idle_loops` finds both shapes in the ROM at reset. Musashi's instruction hook
(`m68kconf.h`) calls `watch_hit` at a loop's head, through a byte map of watched addresses:

- **Scan:** the hook learns the cycles of one pass over an empty slot. It then skips the
  following empty slots by moving A4 and D4 on. The next `btst` sets the flags again.
- **Spin:** a pass that comes back with every register and SR the same, and with nothing
  written or read from the UART in between, repeats until the slice ends. It is skipped in whole
  passes.

In both cases at least one cycle is left, so the slice ends on a real instruction. The skipped
cycles go through `m68k_modify_timeslice` and are added back to the slice's count.
`M1_NO_SOUND_IDLE_SKIP=1` turns this off. About two-thirds of the 68000's cycles are skipped
in Wing War and SWA and three-quarters in VR.

Musashi also ran a `setjmp` on every `m68k_execute` (on macOS and Android this saves the signal
mask, a system call). It also copied the 16 registers before every instruction. Both serve
`m68k_pulse_bus_error`, which nothing here calls. They are now behind
`M68K_EMULATE_BUS_ERROR`, which is off. On the Mac this `setjmp` was three-quarters of what
remained of the 68000.

The Z80 has no loop to skip: its hot helpers find their dual-port RAM bit ready on the first
check. Its timers are checked only when one is due (`m_ctc_due`). Wing War runs CTC channel 2
with no interrupt every 16 cycles, though, so that check still passes after most
instructions. The exact count depends on each instruction's length, so `ctc_advance` was
only made a single pass.

The output is unchanged. With the harness (`tools/model1run.cpp`) the WAV and every frame's
hash were identical to before for Wing War, VR and SWA:

- 3,600 attract frames.
- 5,400 scripted gameplay frames, with the skip on and off.

`make test-m1audio-idle-skip` runs a small hand-assembled sound program with both loop shapes
and a UART interrupt. It checks that the program sends the same bytes and plays the same
samples with skipping on and off, and that skipping happened. On the Mac the harness ran at:

| Game | Before | After |
| --- | ---: | ---: |
| Wing War | 287 frames/s | 294 frames/s |
| VR | 505 frames/s | 527 frames/s |
| SWA | 997 frames/s | 1,110 frames/s |

There the 68000 dropped from 5.3% to 1.2% of a Wing War run (in `sample`). On the phone, two
pairs of 70 s Wing War runs measured game time per frame of 6.76 → 6.57 ms and 7.16 → 7.11 ms.
That is within the run-to-run noise, and pictures shown per second were unchanged, because the
picture, not the game thread, limits the phone.

## VR renderer optimizations on macOS

The Android partial HUD update and early face rejection paths also run for
VR on Apple builds, with the same full-rebuild fallback and face exclusions.
The Android Performance Hint remains Android-specific.

On an AC-powered MacBook Pro with an Apple M5 Max and 48 GB RAM, eight
fixed-input trials used a hidden window, Metal 3D and GPU composition,
1x, AA off, 16:9, and a 120 FPS target on a 120 Hz screen. Each measured
game frames 3850–4850, about 17.38 seconds and 2,085–2,086 new pictures.
The order was baseline, HUD, clip, both, both, clip, HUD, baseline.

| Configuration | Preparation p50, runs 1 / 2 | Preparation p95, runs 1 / 2 |
| --- | ---: | ---: |
| Neither | 2.034 / 1.681 ms | 2.732 / 2.577 ms |
| Partial HUD only | 1.956 / 2.027 ms | 2.542 / 2.665 ms |
| Early rejection only | 1.932 / 1.821 ms | 2.704 / 2.579 ms |
| Both | 1.599 / 1.867 ms | 2.212 / 2.553 ms |

All trials reached 119.98–120.00 new pictures/s, with no pass-start
gaps over 30 ms; per-run gap p95 was 8.425–8.453 ms. Preparation here
is the trace's draw plus composition time. The preparation times varied
between repeats, so these runs do not establish a consistent speedup
or an FPS improvement on this already capped machine. These are app-side
pass-start timings, not display scanout or exact submission timings.

In a separate instrumented `both` run, the dispatcher was in active race
mode `0x14` at both boundaries, and 499 successful partial updates with
visible dirty bands occurred between them. The counter instrumentation
was not part of the timing trials. The GPU reported no errors and no
CPU/GPU picture checks were performed. These measurements do not validate
appearance; manual macOS widescreen gameplay validation remains pending.

For repeatable nonvisual measurements, `M1_VR_BENCHMARK` selects
`baseline`, `hud`, `clip`, or `both` on the macOS VR host. With an
isolated working directory and `M1_DATA` directory, `M1_ROMS` pointing to the ROM directory,
`M1_HIDDEN=1`, `M1_G3_NO_VERIFY=1`, and `M1_TRACE` naming a trace file,
run `vr-native --scale 1 --aspect 16:9 --arcade`. The benchmark forces
the fixed inputs and settings above, logs its frame boundaries and game
mode, and does not save ordinary game settings or state.

### Early face rejection across games

The early classification is now enabled in the shared renderer for all
games and platforms. It retains the exclusions for cached face colours,
open-edge processing, and colour callbacks, and preserves the original
clipper's handling of crossing faces. A nonvisual regression test checks
an off-screen face followed by linked visible geometry, depth and projected
coordinates, and the colour-callback exclusion.

On the same MacBook Pro, four Star Wars Arcade fixed-input runs compared
early rejection off/on/on/off during game frames 3850–4850. Each used a
fresh isolated data directory, hidden window, Metal 3D and GPU composition,
1x, AA off, 16:9, and a 120 FPS target on a 120 Hz screen. Both
boundaries were in sequence `0x0d`, with the same game timer values in
every run.

| Early rejection | New pictures/s | Preparation p50 | Preparation p95 |
| --- | ---: | ---: | ---: |
| Off, first | 120.00 | 5.059 ms | 6.216 ms |
| On, first | 120.00 | 5.070 ms | 6.291 ms |
| On, second | 119.98 | 5.094 ms | 6.218 ms |
| Off, second | 120.00 | 5.093 ms | 6.202 ms |

The windows contained 2,086–2,104 new pictures over 17.38–17.54 seconds.
No pass-start gap exceeded 30 ms; per-run gap p95 was 8.376–8.425 ms.
Preparation is draw plus composition, and pass-start gaps are not exact
submission or scanout timing. These capped runs show no measurable
performance improvement. In a separate instrumented on-run, about 5.50
million of 11.91 million eligible face classifications in the interval
were rejected early; the instrumentation was absent from the timing runs.
No rendered-pixel comparisons were performed, and manual visual checks for
the other games and measurements on other platforms remain pending.

For the SWA comparison, start in an isolated working directory with
`M1_DATA` pointing there and `M1_ROMS` pointing to the ROM directory; set
`M1_HIDDEN=1`, `M1_G3_NO_VERIFY=1`, `M1_TRACE` to a trace file, and
`M1_SWA_CLIP_BENCHMARK` to `off` or `on`. Run
`swa-native --scale 1 --aspect 16:9 --arcade`. Like the VR benchmark,
this uses fixed inputs, logs measurement boundaries and leaves ordinary
saves and settings alone.

## The TGP's rounding

VR's attract race differed from a cabinet video: at the tunnel exit the green car (car 0) drove
beside the blue/white one, where the cabinet's blue/white car exits alone. The camera script and its
timing matched exactly, and the result did not depend on CPU speed (8 to 18 cycles per instruction),
EEPROM, the analog inputs, or nudging a car mid-race. Cars 1-7 follow scripted lines; only car 0,
driven by the player's physics, was sensitive, and to float rounding.

Both VR's and VF's TGP programs execute `stmh 0x360a0007` at startup, and bits 1-2 of the mode
register are the rounding mode (3: toward zero). MAME applied the field only to `cfxd`, the
float-to-integer conversion. `mb86233_device::run` now sets the host rounding mode from the register
for the TGP's float ALU and restores the host's afterwards.

That was not the cause of the difference, though. At race start the game does not clear several of
car 0's fields, so each race inherits them from the race before. The one that matters is car 0's
rank index (record offset +0x123): the boot code clears battery RAM, the first medium-course race
runs with 0, and the next attract race sets it to 15, so every later medium-course race differs from
the first. SEGA AGES Virtua Racing shows the later race from its first attract loop (the green car
close behind on the bridge, past the red car in the tunnel), with either rounding; the other video
was from MAME, which like a fresh board shows the first. The port follows SEGA AGES: VR's gameplay
hooks set the rank index to 15 right after boot.

## Bringing up Star Wars Arcade

Star Wars Arcade (SWA) was added in stages: load the board correctly, boot on the interpreter,
check the cabinet's controls, implement the missing sound board, play repeatable games, then
recompile them. Reusing Virtua Racing's game registration and build rules was useful; copying its
assumptions about controls, code addresses or gameplay state was not.

### ROM layout before game-specific workarounds

The runtime ZIP loader and the development region builder must construct the same memory. SWA's
program is loaded at `0xf80000` and mirrored at `0x000000` and `0x080000`; the sound program is
byte-swapped and reloaded at `0x80000`. These are explicit operations in both loaders, not padding
that happens to contain a useful copy. The profile and ROM tables also include the TGP program,
polygon/data ROMs and the extra sound board's Z80 and MPEG data.

The supported archive is MAME 0.289's US set, with `315-5711.bin` CRC32 `6a21f304`.
Checking its checksum establishes which dump was tested, not that its geometry is
hardware-perfect. The Japanese `swaj` program is not covered by these tables.

### Use the geometry program already in the archive

The archive contains a program for the MB86233, so a complete SWA-specific high-level geometry
simulation was not the starting point. The V60 interpreter runs the game while the existing
MB86233 core executes the supplied TGP program. SWA has no geometry HLE implementation.

Reaching a title screen alone would not establish that the FIFO or scheduling works. The boot
test repeats two 1,800-frame cold boots and compares CPU/picture checkpoints, polygon counts,
TGP work and interrupt counts. Every frame checks conservation of input/output FIFO words,
queue peaks within 16 words, no empty-result waits and no TGP execution-limit hits. Input waits
are expected: the geometry program waits when the CPU has not supplied more commands.
Separate timing checks exercise the timer at period times 2,048 clocks and vblank at line 384
of 424, and the ROM-backed boot checks the audio sample count against elapsed board time.

With this set, the first polygons appear at frame 1106. By frame 1800 the TGP has consumed
24,559 input words and returned 24,750 output words, with both queues drained. Those are useful
reproducibility observations, not a measurement of cabinet latency: the TGP still runs on demand,
not on a cycle-accurate parallel scheduler.

### Let the cabinet's input test settle the wiring

The two seats are Pilot and Gunner, not two copies of VR's driving controls. Both seats' firing
buttons share the I/O board's player 1 byte: Pilot laser/torpedo are `0x01`/`0x02`, Gunner
laser/torpedo `0x04`/`0x08`, and the Pilot's view button is `0x10`. Start is system bit `0x10`;
the host's two Start controls operate that same cabinet button. Routing player two to a separate
player byte would silently lose the Gunner's buttons.

The Pilot's stick uses ADC channels 0 and 1, throttle channel 2, and the Gunner's stick channels
4 and 5. The ROM-backed control test uses the host's routing and analog conversion, then checks
the cells and markers on the game's own INPUT TEST pages. This tests what the game receives,
not merely whether the host changed a byte.

The factory-calibrated stick range is 27-227, centred on 127; throttle is 28 (FAST) to 228
(SLOW), centred on 128. MAME's throttle range stops at 200, which only reaches about -72 on
the game's test; the host uses the full calibrated travel. Out-of-range values can produce
INVALID VALUE rather than extra travel. X is reversed by the hardware mapping; Y follows the
cabinet, so forward dives, with an optional host inversion. The cabinet's recalibration procedure
has not been tested: the host mapping assumes the factory calibration.

### The missing hardware was the MPEG sound board

SWA retains the Model 1 sound board (68000, YM3438 and two MultiPCMs), but adds Sega's
Z80 Digital Sound Board. Loading its ROMs without implementing the board cannot produce its
music. The port follows MAME's `dsbz80.cpp` and MPEG Layer I/II decoder, keeping their attribution
in [the MAME source inventory](../third_party/mame/README.md).

Every byte sent on the 68000 sound board's serial link also reaches the DSB's i8251 receiver:
31.25 kbaud, one byte per 320 microseconds. The Z80 program interprets the commands and controls
start/end addresses, looping, volume and pan; it is not replaced with a host-side song lookup.
Addresses can be latched while a stream is playing, which matters for loops and multi-part music.
The board is instantiated only when its `mpegcpu` and `mpeg` regions are present, leaving VR
and VF on their existing sound path. Its 32 kHz output is resampled into the 48 kHz host mix
and follows the music-volume control.

A listening check found a bug that successful MPEG decoding did not catch. The resampler's last
interpolation in a scanline slice could need a source sample the Z80 had not delivered yet:
samples arrive at instruction boundaries. Keeping the resampler two source samples behind
production fixed the distortion. Before that, signal-to-error was only about 20 dB. The attract
test now compares the mixed theme against the stream's own decode at the board's volume:
over 60 dB required, about 68 dB measured. A separate comparison with ffmpeg's MP2 decoder
agreed within 2 LSB. Comparing the mixer to its own decoder checks the resampling and mixing;
the independent decoder comparison checks a different part of the chain.

The theme is not expected immediately at boot. The earlier Star Destroyer fly-by uses the
ordinary sound chips; the DSB receives stop commands. Command `01` starts the stereo theme at
`0x334000` around frame 3202, with the opening crawl's logo. Stub-program tests cover UART
pacing, receiver enable/overrun and register latching; ROM-backed tests cover the real trigger,
1,152 samples per MPEG frame and the mixed audio. Gameplay tests also require an in-game
stream outside the theme range and a loop without another trigger.

One early hypothesis was that the main game waited for sound during boot. A silent run disproved
that: its RAM matches the sound-enabled run through frame 8000. Headless coverage and lockstep
can therefore run silently, while separate gameplay tests exercise the sound-enabled path.
Hardware verification remains open for the Z80 clock (MAME's 4 MHz estimate), the volume
register's top bit, ignored ports `0xea`/`0xeb`, and the final music/effects balance.

### Observe game state instead of borrowing VR's addresses

The first gameplay probes paired screenshots with RAM observations. VR's camera/mode addresses
do not identify SWA gameplay: the shared camera-based `past_boot()` check stays false even when
SWA is flying. Rather than invent camera addresses to satisfy that assertion, the script checks
state the screen helped identify.

| Battery RAM address | Observation used by the checks |
|---|---|
| `0x40f008` | Sequence: 1-9 attract, 11-13 credited/playing, 14 game over and rankings |
| `0x40f334` | Time remaining, little-endian 16-bit, in 1/30 second units |
| `0x40f410`, `0x40f510` | Pilot and Gunner scores, 32-bit BCD |
| `0x40f100` | Ten Pilot ranking entries, eight bytes each |
| `0x40f150` | Ten team ranking entries, twelve bytes each |

The script inserts coins at frames 1300 and 1340 and opens the mode menu with Start at 1400.
Centred selects PILOT; pulling back during mode selection chooses PILOT & GUNNER, which needs
a third credit. Start confirms the mode and mission. Flying uses a seeded random sequence of
stick targets, eased toward each target, with throttle changes, laser bursts and torpedoes.
All of this is cabinet input: it does not write a score or force a gameplay state.

The checks require credit acceptance, the expected mission's initial clock, a decreasing flight
clock, a Pilot score, game over and return to attract. The Gunner run must also score for that
seat. Ranking checks happen on return to attract, after name entry is finished, not as soon as
game over starts. The team uses a separate table and the BCD sum of both players' scores;
looking for the Pilot's score in the solo table was the wrong test.

With seed 12345, Rebel Attack's flight starts at frame 3206. The solo script reaches
game over around frame 16,700 and returns to attract around 17,700. The original centred-Gunner
run finished at similar times; moving its aim changes the outcome and extends the run (below). These runs verify a final
score in the rankings, not deliberate entry of a particular name. These gameplay tests run for
22,000 frames; the later continuation test needs 36,000. Minimum-length enforcement is enabled
with checks, not for short diagnostic runs.

### Training needed a different ending check

The `training` scenario uses the same Pilot controls, but pulls the stick back during frames
1510-1539 in the mission menu. Screenshots confirmed the highlighted Training choice and
TRAINING MODE in flight. The initial clock gives a persistent automated discriminator:
120 seconds for Training, versus 180 for Rebel Attack. Merely reaching a flight would have
allowed a broken selector to pass by playing the default mission.

The raw clock includes a fractional part, so the mission check compares whole seconds rather
than demanding exactly `120 * 30` or `180 * 30`. In the observed Training run the initial
value was 3615, not 3600. Flight starts at frame 3506; the Pilot scores, game over is reached
at 10732 with time still left, and attract returns at 10736.

Reusing Rebel Attack's ranking requirement initially failed. Screenshots showed the Training
ending goes through GAME OVER without name entry; the final score is not added to the normal
ranking table. Training now checks that both ranking tables remain unchanged. The baseline is
captured after boot, when credit acceptance is observed, not at frame one: cold boot initializes
the tables, so comparing with uninitialized battery RAM would falsely report a Training change.
This verifies an ended Training run, not successful completion of all its objectives.

### Native recompilation: low ROM and unusual returns

SWA executes from `0x0c0000-0x0fffff`, outside the analyser's original code ranges. Adding
`0x000000-0x0fffff` to code discovery enabled the shared recompiler. VR and VF output was checked
with and without the change using identical hints; their listings and maps were unchanged.
Regenerating coverage can independently change a map, so a comparison using different coverage
recordings would not isolate the analyser change.

The next failures were missing entries, not divergent V60 arithmetic. SWA sometimes pushes a
return address and branches instead of making an ordinary call. Its reset pushes a PSW and
the next address, then runs `RETIS`. In native code, a return unwinds a host call frame; when
there is no matching caller, dispatch eventually reaches the runtime, which needs that destination
as an entry. The first examples were `0x0fff75` and `0x0ff90c`.

A special analyser rule for returns to the next instruction was tried and removed. Treating
every pushed PC-relative address as a function would also catch data addresses and change the
other games. The existing explicit-hint mechanism was sufficient: the runtime logs missing
destinations as `entry` lines in `build/cov/swa/runtime_entries.txt`; the next recompile includes
them. Recompile, run, collect and repeat until strict lockstep reports no interpreter fallbacks.
Adding entries can expose further destinations formerly hidden inside an interpreted region,
so one successful collection pass is not necessarily the last.

The shipped `assets/games/swa/swa_map.txt` contains addresses, not ROM code. Both `make swa` and
`make swa-native` use startup-native execution. The generated-C++ build remains a development
alternative. All five scenarios (default Rebel Attack, `gunner`, `training`, `continue`,
`progression`) run 36,000 frames
of strict native and generated-C++ lockstep: CPU registers after every scanline, battery/work
RAM and rendered frames after every frame, with no runtime interpreter fallback. This does not
mean every opcode is emitted directly as host instructions; supported handler calls remain
part of the recompiler's normal implementation.

Manual play extended the map beyond scripted coverage: successive logged sessions found 94
and 51 previously missing addresses. Each expansion retained existing entries and was checked
again against the scripted scenarios. `REC_VERBOSE=1` reports new fallback destinations; the
entry file collects them automatically, provided its parent directory exists. These logs record
addresses, not the player's inputs, so they cannot replay the session or prove that newly covered
manual paths match the interpreter. Likewise, zero GPU errors in a log is not a CPU/GPU image
comparison when that comparison was disabled.

### Automating the Gunner's aim

The original team script fired the Gunner's weapons but left the stick centred. A Gunner score
proved that firing and hits worked; it did not prove either aiming axis worked. The shared
`script_inputs` only had room for three analog channels, whereas the Gunner uses ADC 4 and 5.
The input array now covers all eight channels, with every unused channel defaulting to -1
(leave unchanged). The headless runner, coverage collector, lockstep and tests all apply the
whole array, separately from the three digital input ports.

This change had a subtle compatibility trap: assigning three values to a larger `std::array`
zero-initializes the remaining elements rather than retaining their -1 defaults. VR's qualifying
driver used those assignments. It now sets only channels 0-2 explicitly, preserving inactive
channels and its existing steering/pedal sequence.

The team scenario holds the Gunner centred until frame 3700, then cycles each axis to its low
and high endpoints for 120 frames, keeping the other centred: right, left, down, up. It uses
no extra random numbers, so the Pilot's seeded steering and throttle are unchanged. Checks
require both scores and all four directions in the calibrated Gunner input fields, signed Y/X
at `0x40f340`/`0x40f342`. Controlled observations gave Y endpoints -4550/+4550 and X
-6400/+6400, zero at centre. The gameplay checks demand substantial travel in both signs,
not merely a one-bit change.

Those RAM fields alone would still only establish that the game received the axes. A separate
regression compares five cold-boot team runs, identical until frame 3700: neutral, X low, X high,
Y low and Y high. For the controlled interval the Pilot is centred and both players release
their firing buttons. At frame 4000 the Gunner's yellow-green reticle is identified separately
from the green Pilot label. Low/high X moves it right/left by 141 pixels, and low/high Y moves
it down/up by 93. The test requires over 100 horizontal or 70 vertical pixels, at most two
pixels of cross-axis displacement, and an identical picture outside small bounds around the
old and new reticles. Thus swapped axes, wrong inversion, ignored channels and accidentally
steering the Pilot cannot pass just by producing a score.

ROM-free input-sequence checks also require repeatable sweeps, unchanged Pilot flying controls
and unused channels left at -1. `test-swa-gameplay` includes the on-screen isolation check and
now runs the moving-Gunner scenario with sound on native code too, requiring no interpreter
fallback. With seed 12345, four directions have been observed by frame 4062, game over comes
at 19614 and attract at 20557, still inside the 22,000-frame test. Its team score is checked in
the rankings as before. The coverage recording is updated for this changed run, and strict
native and generated-C++ lockstep cover it.

### Continuing after mission failure

The next script needed feedback rather than another absolute frame schedule. Screenshots and
battery-RAM snapshots identified a continue offer as sequence `0x40f008 == 13`, subsequence
`0x40f009 == 12` and timer `0xffff`. The unset timer matters: a failed mission need not have
an ordinary zero clock. Subsequence 1 was observed during the following mode/intro transition;
these observations are not a complete decoding of every game state.

The `continue` scenario uses the normal seeded solo Rebel Attack until that first offer.
It centres the Pilot and releases firing, inserts a coin 30 frames after detection, presses
Start for YES at +150, then confirms the centred PILOT choice 180 frames after the mode
transition is observed. The reference machine supplies the observations for both sides of
lockstep. No game state is written, and the underlying Pilot random sequence keeps advancing.

The credit counter at `0x40f0e0` corrected an early assumption. A new solo game costs two credits,
but a solo continue costs only one: a two-coin probe left one credit after resumption. The
final script inserts exactly one, observes it accepted, then requires zero remaining credits.
Accepting continue also resets the Pilot score rather than preserving it. A fresh 180-second
clock alone is not enough: checks require the reset score, spent credit, resumed countdown,
a new positive score and a second continue offer. That offer gets no further coin or Start,
so the script verifies expiration, final game over, name-entry completion and the second
attempt's score in the solo rankings.

With seed 12345 the first offer appears at frame 14506, holding BCD score `5001`; the coin is
observed at 14543. The reset clock/score is observed at 15001, countdown at 15746 and a new hit
at 16269. The second offer arrives at 27045 with BCD score `5482`, game over at 31775 and attract
with the final ranking at 32718. The checked scenario therefore requires 36,000 frames.
At that point, coverage and both lockstep targets used 36,000 for all four scenarios through
the existing per-game configuration; the original three sound-enabled gameplay runs remain 22,000.

Two negative runs suppress either the new coin or Start after the first offer. Neither can
reach a fresh 180-second clock or satisfy the continuation checks. Positive sound-enabled runs
compare final battery/work RAM hashes between interpreter and native execution, with no
native fallback. Continue coverage and runtime entries extend the shipped map while retaining
all existing entries; strict native and generated-C++ lockstep compare registers, RAM and
rendered frames throughout. Extending the older scenarios to 36,000 also reaches later
attract playback: their coverage had to be refreshed, and strict runs exposed additional
pseudo-call return entries beyond the original 22,000-frame window. This validates one solo
continuation after failure, not winning the mission, unlimited continues or the PILOT & GUNNER
continuation path.

### Reaching a successful objective with cabinet inputs

Random flying established reproducibility and failure handling, but did not establish a
successful objective. A centred Pilot firing continuously at fast throttle improved the
opening fight without finishing it. Slow throttle ended sooner through damage. The useful
change was selecting PILOT & GUNNER and steering the independently movable Gunner reticle.

The first successful driver keeps the Pilot centred at fast throttle (ADC 28), holds both
laser buttons and pulses both torpedoes for six frames every 90 frames. Starting at frame
3300, it renders every fourth frame and selects the blue pixel nearest the screen centre
inside a bounded gameplay region. The Gunner ADC values follow from the measured reticle
slopes: 1.41 horizontal and 0.93 vertical pixels per input unit, with both axes inverted and
clamped to the calibrated 27-227 travel. This is deliberately a simple visual heuristic,
not a general enemy recognizer: blue engine details can attract it too. It only observes
rendered pixels and sends cabinet inputs; it does not modify enemy data, scores or timers.

Screenshots established what the observed transitions meant. With seed 12345, sequence 13's
subsequence changes from 3 to 4 at frame 8568, and the screen says "Proceed to engage the Super
Star Destroyer." The timer pauses at raw value 2630. At frame 9574 subsequence 5 begins; the
screen shows the new flight and "Time Extend 60", and the timer becomes 4430, exactly 1800
ticks higher. The next-stage clock then counts down. This proves completion of the opening
objective and entry into the next stage, not destruction of the Super Star Destroyer or a
complete Rebel Attack victory. The exploratory run later failed in that next stage.

The initial interpreter-only probe became the shared `progression` scenario, usable by the
runner, coverage collector and both lockstep backends. Its visual feedback is sampled before
emitting the following frame's inputs: frame 3301 reads frame 3300, then every fourth frame.
This preserves the successful probe's one-frame feedback delay even when tools render every
frame. Integer ratios express the measured reticle calibration, with stable scan order for
equally near target pixels. Inputs do not depend on the random seed. At the default 1x, 4:3
settings the shared driver reproduces the original briefing and next-stage timings; resumed
countdown is first observed at frame 9576.

With checks enabled, progression requires credit acceptance, the 180-second mission, flight,
both seats scoring, the ordered flight/briefing/next-stage transitions, the exact 60-second
addition and resumed countdown. It fails if the game ends before next-stage flight. Unlike
the failure/ranking scenarios, its goal is successful progression, not game over; the minimum
checked run is 10,000 frames. The existing per-game coverage/lockstep configuration records
36,000 frames, including the later playback after that goal has been met.

`swa_gameplay_test build/swa --progression` (also `--objective`) exercises this shared driver.
Interpreter runs with and without sound and a native run with sound must agree on final
battery/work RAM, with no native fallback. A second driver with a different seed must emit
the same inputs throughout. A negative run with both seats' firing disabled must reach flight
but neither success transition within 10,000 frames, and cannot satisfy the scenario's checks.
These checks also run in `make test-swa-gameplay`. Progression coverage and missing native
return entries extend the shipped map while preserving old entries; strict native and
generated-C++ lockstep validate registers, RAM and rendered frames for the new path too.

### Investigating the Super Star Destroyer stage

The first progression driver enters the destroyer stage but does not complete it. With the
default settings and centred Pilot at fast throttle, shields are exhausted and failure
subsequence 11 begins at frame 11358, well before the remaining clock expires. Slower speeds,
constant stick deflections, short climbs, timed turns, seeded evasive steering and aiming at
bright engine structures did not produce a successful route. These experiments are not new
success checkpoints, and the existing opening-objective regression remains unchanged.

An explicitly approved easier-settings experiment used only the cabinet's Test and Service
inputs, without loading or saving the user's battery RAM or EEPROM files. From cold boot,
after 1300 frames, a ten-frame Test press and 60-frame release opens the test menu.
Seven Service presses (each with the same press/release spacing), then Test, open GAME
ASSIGNMENT. The three sliders are GAME DIFFICULTY #1 (PLAYER), #2 (ENEMY) and #3 (TIMER),
all initially 3/5. Starting on EXIT, Service selects the first slider; three Test presses
cycle it through 4/5 and 5/5 to EASY 1/5. Repeat Service and three Test presses for each of
the remaining two sliders. Two Service presses then Test return to the main menu; four
Service presses and Test exit test mode.

Screenshots confirmed all three settings at 1/5. With this setup, the initial clock is
6015 ticks (200 whole seconds, rather than 180), and the first stage transition adds
1950 ticks (65 seconds, rather than 60). Those differences are intentional operator settings,
not a reason to relax the default progression scenario's exact 60-second bonus check.
In the centred fast run, the first briefing appears at local gameplay frame 9524,
next-stage entry at 10530 and failure at 13692. Other tested easier-setting routes also
failed; easier settings alone have not established completion of the second objective.

A short-climb variant additionally exposed a repeatable renderer fault. After the same
operator setup, the normal progression inputs are used except for Pilot Y=227 during the
first 60 frames of subsequence 5, then Y=127 again. AddressSanitizer on the renderer identifies
an invalid read at `m_tgp_ram[tex_adr - 0x40000]` in `model1::push_object`. A diagnostic run
observed texture address `0x7d082d7f`, outside the texture RAM range `0x40000-0xfffff`, with
polygon cursor `0x2d7d18` and flags `0xbebad975`. The existing special-case rejection of
texture `0xffffffff` did not cover this request.

Tracing the CPU writes established that this was not a misaligned display list. At machine
frame 17693 (including the operator-menu setup), command 1 at list-buffer 1 offset `0x720`
contains texture `0x7d082d7d`, polygon `0x082d7d08` and size zero. The ROM emitter at
`0x0c197f` copies the texture from `4[R0]`; `0x0c1984` copies the polygon from `[R0]`.
Here R0 is `0x0d93ce`, an address inside executable program code, not an object descriptor.
The renderer's two texture-increment flags account for the eventual `0x7d082d7f`.

The observed caller explains that bad pointer. At `0x0e463a`, the ROM loads the 16-bit
counter at `0x40[R20]` into R5, decrements it and stores it back. At `0x0e474e` it tests only
the **byte** sign before selecting the object. Once an underflowed counter's low byte becomes
nonnegative again, the test admits it despite the remaining upper bits. The byte-sized
doubling at `0x0e4752` preserves those bits; at the fault R5 changes from `0xff3c` to
`0xff78`. The indexed `movea.w` at `0x0e4755` then scales by four:
`0x995ee + 4 * 0xff78 = 0xd93ce`. The previous rendered frame similarly used `0xd93d6`.
This traces the malformed descriptor to actual ROM instructions in this execution; it does
not establish what original hardware displays for these out-of-range requests, or justify
patching the ROM's counter, scores, timers or game state.

The host renderer now rejects out-of-range object texture addresses with an explicit
diagnostic containing the frame, original request and current cursors. It also bounds the
initial vertices and each subsequent polygon against the selected ROM/RAM allocation, and
checks texture increments before access. VF's legitimate `0x3ffff` pre-increment seed is
accepted, but an actual read must still fall within `0x40000-0xfffff`.
A malformed stream stops that object, preserving
already decoded geometry and restoring temporary view offsets; subsequent valid objects
still render. No guessed hardware address mask or fabricated geometry is applied.

`make test-swa-video` includes the real-input reproducer as well as the name-entry check.
The reproducer performs the operator sequence above, uses the shared progression driver,
applies the 60-frame climb, confirms the exact executable-code descriptor is emitted, and
continues to local gameplay frame 14500, past the former crash. Renderer-instrumented
AddressSanitizer passes the same route. Synthetic tests cover both observed malformed
requests, texture boundaries and increments, truncated ROM/RAM vertices and records,
unterminated streams, valid termination at the final word, and visible valid geometry before
and after a rejected request. Shared VR HUD/video checks and the sound-enabled SWA
progression regression also pass. The second objective remains unfinished; this is a
renderer safety fix, not evidence of a successful new route.

With the crash fixed, route discovery resumed using the same real operator settings and
ordinary controls, without infinite shields, frozen timers or RAM writes. Tests included
red target-box aiming, two-axis evasive orbits and smaller course-preserving variants,
Pilot tracking of the existing blue-pixel target at four gains, torpedo pulse periods of
12/30/60/180 frames, throttle changes and radar-image steering with both polarities.
None reached a verified second-objective completion.

Some apparent improvements were misleading. A 360-frame orbit with amplitude 60 survived
until local frame 18976, but screenshots showed empty space outside the trench for much of
that time. Pilot tracking at half the Gunner ADC offset, with 30-frame torpedo pulses,
survived to timeout and failure at frame 19870; its scores stopped increasing and it also
went off course. Longer survival alone is not route progress. The briefing explicitly
identifies the **Main Engine** as the target, so the unresolved problem remains following
the trench to that objective, not merely avoiding damage.

Read-only RAM sampling and CPU write tracing also located the authoritative shield word
at `0x40f772` (16-bit); the high byte at `0x40f31f` is a copied display/state value, not
the authoritative counter. The ROM copies the word at `0x0c43e9`, and subtracts damage
at `0x0c7f66`. The centred easy run shows repeated `0x40` deductions through caller
`0x0c736b`, plus occasional `0x100` deductions through `0x0c7f33`; the latter follows
a negative geometry-query result in the routine at `0x0c7ef7`. These observations are
diagnostics only: no shield values were changed, and no experimental route was promoted
into the shared progression driver.

### Tracing the destroyer course

The next investigation measured **forward position**, rather than treating survival time or
score as evidence of following the trench. The ship object is addressed by
`0x400000 | read16(0x40f408)`; it was `0x40bc80` in these runs. Its offsets
`+0x0c`, `+0x10` and `+0x14` hold float32 world X/Y/Z. The 16-bit angles at
`+0x18`, `+0x1a` and `+0x1c` are pitch, yaw and roll, in 65536 units per revolution.
The movement routine at `0x0c69dc` transforms the forward velocity by those angles and
integrates the resulting position. The integer world origin at
`0x40f736/0x40f73a/0x40f73e` was `(-281600, -56649, 384000)`.
Those values allow trajectories to be compared in local trench coordinates.

With the approved easy settings, stage 5 starts at local gameplay frame 10530.
At frame 10560 the ship is approximately `(-281650, -55439, 379550)`, or
`(-50, 1210, -4450)` relative to the origin. Centred inputs hold yaw almost zero
and advance down +Z. By frame 11340 the ship reaches local Z=51010 with shield
word still 1472. Near local Z=55200 it encounters an obstruction; later positions and
headings show repeated reversals in the same region, not continuous passage along the trench.

Tracing the actual terrain queries at `0x0c6f7d` explains why looking only at the ship
centre misses the first collision. At machine frames 15320–15326 the ROM tests three
swept segments, including a wingtip in the adjacent grid cell. The centre still lies on
one side of the cell boundary while that wing reaches the neighbouring wall. The two
queried cells encode collision meshes `0x58d` and `0x5a3`. The read-only decoder reproduces
an obstruction for the swept wing envelope, although the corresponding centre-only
segment is clear.

The active collision-grid selector at `0x40f77a` is 6; the dispatch selector at
`0x40f77b` is 25. The table at program-ROM `0x0a06d2` selects the grid at `0x081a40`.
The lookup at `0x0c6e6c` subtracts the world origin and indexes an eight-column,
224-row grid with 1024-unit cells and a 4096-unit offset. Each word contains two
16-bit collision-mesh indices; `0xffff` means no mesh. Coprocessor data-ROM word
`0x10` points to the mesh directory. Each directory pair contains a quad count and
word address; each quad contains four XYZ vertices, a plane equation and one extra
word. This is the format already decoded by the shared `intercept` implementation.
It is not a table of ready-made Pilot waypoints.

A session-local planner used that geometry to derive candidate paths, checking swept
segments with an expanded envelope and exploring lateral and vertical changes. A separate
experimental driver reads the ship's pose and supplies clamped normal Pilot ADC inputs;
it never writes the pose, shields, timers, scores or stage state. In a checked run,
the first obstruction is passed with shields unchanged: local Z advances from 55295
at gameplay frame 11400 to 76698 at 11700, with the shield word still 1472.
The path follower subsequently reaches approximately local Z=102000 while shields remain,
before losing the course at another constriction. This is measurable down-trench progress,
unlike the earlier empty-space evasive runs.
Repeating that run produced exactly the same 41 sampled pose/shield records; the maximum
sampled forward distance with shields remaining was 101702.88 units. The ordinary
sound-enabled progression regression still matches silent, interpreter and native execution.

Neither the offline path nor the feedback controller is a verified solution. Larger
clearance margins, different lookahead distances, feedback gains and slower throttles
did not establish second-objective completion. The mesh planner's ideal swept path
does not guarantee the real ship can track it through the game's steering dynamics and
collision responses. No experimental follower replaces the shared progression scenario.
That localized the next investigation to the roughly 90000–102000-unit section,
rather than another blind search over whole-stage inputs.

### Correcting the experimental trench follower

Two-frame pose samples and the ROM's actual collision-result branch at `0x0c712a`
revealed an earlier divergence. The original follower first hits terrain at gameplay
frame 11711, local Z approximately 77438, with mesh `0x618`. Immediately before the
hit, altitude is 1122 while the future waypoint is 944. The collision changes the
heading, and later collisions compound the error. The roughly 102000-unit reversal
was therefore not the first tracking failure.

The steering trace explains why increasing a generic feedback gain was not enough.
The two Pilot axes have different semantics:

- `0x0c66e8` reads Pilot Y through `0x0f3376`, multiplies its normalized value by
  `0x92` (146), negates it and stores an **absolute pitch target**. The subsequent
  response moves actual pitch towards that target, approximately one sixteenth of
  the angular error per update, with a step limit. Treating pitch input as a command
  proportional to desired-minus-actual pitch introduces an unwanted angular offset.
- Pilot X instead changes an **integrated yaw target**. `0x0c67a2` adjusts the
  normalized input by forward speed; `0x0c6712` then incorporates auxiliary steering
  state and subtracts six times the result from the yaw target. Actual yaw follows
  that target with a different response. It is not the same controller as pitch.

The ROM also calibrates and dead-zones the ADC values before steering. At `0x0c0709`
it subtracts the stored axis centre, multiplies by 32, divides by the stored scale
and adds 128. The operator setup used here has centre 128 and scale 96, with input
inversion enabled. `0x0f3376` maps calibrated values below 128 relative to 128, maps
values above 136 relative to 136, and returns zero in between; the result is limited
to -56 through 56. Small changes around raw stick centre therefore do not produce
the assumed proportional steering command.

The session-only correction searches the legal 27–227 ADC range through this
read-only calibration mapping. Pitch selects the input closest to
`-desired_pitch / 146`, rather than feeding back pitch error through the old stick
gain. Yaw uses heading-error feedback to request a normalized turning input, accounts
for the ROM's speed-dependent gain, and inverts the same calibration/dead-zone
mapping. Its normalized request is limited to +/-28, below the strong-input
threshold of the separate roll-manoeuvre path. This remains an approximate follower,
not a replacement implementation of the game's flight dynamics.

With the existing 240-unit-clearance candidate path and 2000-unit lookahead, the
corrected controller clears both the first divergence and the later constriction.
An explicit check requires successive local-Z checkpoints while the shield word is
greater than 1 and no greater than the stage-entry value 1472. It also rejects any
terrain-hit callback from gameplay frame 11001 through the last checkpoint:

| Local-Z checkpoint | Gameplay frame | Actual local Z | Shield word | Terrain hits in checked interval |
|---|---|---|---|---|
| 110000 | 12211 | 110075.25 | 960 | 0 |
| 120000 | 12387 | 120103.91 | 576 | 0 |
| 130000 | 12557 | 130090.44 | 320 | 0 |

The maximum per-frame forward distance with that live-shield condition is
138102.06 units, compared with the old follower's sampled 101702.88. Rendered
checkpoint images show continued flight inside the trench, not escape into empty
space. Two complete runs produce byte-identical telemetry and the same per-frame
pose/angle, analog-input and shield hash, `a70c08e620116d35`. The ordinary progression
regression still matches interpreter, silent and sound-enabled native execution.

This is **not second-objective completion**. Shield loss remains through other ROM
callers, including `0x0e3fde`, `0x0e3666` and `0x0c7f33`; it must not all be labelled
terrain collision. The run eventually fails at frame 13062. The useful next trace is
those remaining damage sources and target engagement along the now-traversable
section. The corrected probe, candidate path, logs and checkpoint images remain
session-local; the production progression scenario is unchanged. All steering still
uses ordinary cabinet inputs, with no writes to shields, timers, scores or ship pose.

### Separating trench damage and improving target engagement

The next probe kept the same operator settings, candidate path and Pilot controller,
and traced the remaining shield deductions before changing Gunner aiming. There are
three distinct mechanisms in the measured section:

| Damage return address | Deduction | Observed source |
|---|---|---|
| `0x0e3fde` | `0x80` | Fixed expanding hazard, updated by `0x0e3f08` |
| `0x0e3666` | `0x80` | Another fixed hazard, updated by `0x0e354c` |
| `0x0c7f33` | `0x100` | Moving collision sphere, including turret bullets and a larger projectile |

These are the low 16 bits of the damage argument; the upper register bits can be
stale float data. The fixed hazards test horizontal separation against 512 units
and vertical separation against their current radius. Examples are local
`(512, 512, 86528)` and `(512, -512, 110080)`, with radius 768 at impact.
The moving-object test follows the linked sphere lists and compares distance with
the sphere radius. Its `+0x2a` field is a **list link**, not the firing object's ID.

To establish provenance rather than guess from colour, the probe records allocations
at `0x0c0a30`, invalidates old records whenever a slot is reused, and records the
owner when `0x0e59ff` finishes creating a turret bullet. In the control run, the hit
at gameplay frame 11957 comes from a radius-30 bullet created at frame 11879 by
turret `0x406140`. The later impacts at 12281, 12427 and 12737 likewise trace to
turret bullets. The improved run avoids the first and third of those impacts, but
still encounters bullets from other turrets.

The radius-180 impact in the improved run is a different projectile, allocated
through return address `0x0e494b` at frame 12519 and hitting at 12537. Its creation
routine at `0x0e4945` sets a forward speed of 240 and radius 180, then links it into
the moving-object list. It must not be called another radius-30 turret bullet or
a terrain collision.

Destroying an object also does not necessarily remove its danger immediately.
Hazard `0x405e20` enters its destruction routine at frame 12320 but still damages
the ship at 12346. A turret's destruction animation also does not undo an already
fired bullet: the improved run's impact at 12263 comes from turret `0x405e70`, fired
at 12207, one frame before that turret's destruction animation finishes at 12264.
The remaining damage
cannot be solved merely by counting scored hits.

Two visual alternatives were measured and rejected. Recognizing red target boxes
reduced live-shield progress to about 130222 units; connected red-pixel components
also did worse than the existing blue-pixel heuristic. Neither reliably distinguishes
the dangerous objects from other red geometry and effects.

The successful session-local alternative uses the game's own **read-only shootable
list**, from `0x40ed04` to the pointer at `0x40ed00`, with explicit pointer bounds.
The probe captures object-to-camera matrices as the ROM emits display-list commands,
matches the object IDs against that list, and projects their translated origins.
It selects a reachable forward target using depth plus an angular-offset penalty.
This avoids mistaking arbitrary coloured effects for targets.

Projection calibration matters here too. The live display-list header specifies a
200-pixel zoom on both axes, not the initial experimental estimate of 300. Its viewport
maps to centre `(248, 191)` after the renderer's Y conversion. The resulting screen
coordinates are converted through the already measured Gunner reticle slopes,
1.41 horizontal and 0.93 vertical pixels per ADC unit, then clamped to 27–227.
The chosen input is held between actual scene updates. Continuous lasers and the
existing torpedo pulses remain unchanged. The probe never injects a hit, changes a
target's health or writes the shootable list.

At matching forward checkpoints, the result is:

| Local-Z checkpoint | Control shield | Improved shield | Control turret destructions | Improved turret destructions | Control / improved turret shot attempts |
|---|---|---|---|---|---|
| 110000 | 960 | 1216 | 2 | 9 | 38 / 10 |
| 120000 | 576 | 832 | 2 | 12 | 47 / 13 |
| 130000 | 320 | 832 | 2 | 13 | 49 / 14 |

Destructions are observed at the ROM's completed turret-destruction branch, not
inferred from score. Shot counts are attempts at the turret creation routine's
entry, not a claim that every allocation succeeded. Across the complete runs,
turret destructions increase from 2 to 15 and shot attempts decrease from 64 to 23,
although the runs have different lengths. The matched checkpoints are the stronger
comparison.

The session regression explicitly requires at least 832 shield units and 13 turret
destructions, with no more than 14 turret shot attempts, at local Z=130000. It also
requires live-shield progress beyond 145000 and the existing no-terrain-hit check
from gameplay frame 11001 through the 130000 checkpoint. Two runs pass with
byte-identical telemetry and hash `fc56a468eb6db911`. Maximum per-frame live-shield
distance increases from 138102.06 to **148893.06** units. Checkpoint images still show
flight inside the trench. A negative control holds the Gunner at ADC `(127, 127)`
through normal inputs; the improvement assertion rejects it at the 130000 checkpoint
with shield 320, zero turret destructions and 53 shot attempts. The ordinary
sound-enabled progression regression continues to match silent, interpreter and
native execution.

This remains an experimental diagnostic, not a new shared progression checkpoint.
The next terrain hit occurs at frame 12773, after the 130000 checkpoint, and the
run eventually fails at frame 13240 without completing the second objective.
Remaining work is to handle the larger launcher's projectile, engage hazards early
enough for their dangerous death phase to finish, and resolve the subsequent
deflection/collision sequence. The targeting probe, repeatable session make target,
baseline, rejected candidates and verified evidence are preserved outside the
worktree; the production driver is unchanged.

### Avoiding the large launcher volley

The radius-180 projectile that hit at gameplay frame 12537 now has a traced
launcher, not just an allocation site. At the end of creation (`0x0e4a56`), register
R11 identifies the projectile and R20 identifies its owner. The offending owner is
`0x405ce0`, updated by `0x0e3f08`, at world
`(-280576, -59721, 517632)`: local `(1024, -3072, 133632)`. Its firing phase is
`0x0e3b39`, reaching the shared projectile creator through `0x0e3c7d`.
The adjacent launcher is a separate source.

The launcher's byte countdown at `+0x44` resets to 64 and emits seven shots as it
falls through 60, 56, 52, 48, 44, 40 and 36. In this run those launches occur every
eight gameplay frames, from 12519 through 12567. The first projectile,
`0x404890`, starts at `(-280536, -59716, 517132)` with approximate velocity
`(0, 2.95, -239.98)`, then hits 18 frames later. This is moving-sphere damage,
not a terrain collision or the fixed hazard's expanding-radius test.

Prioritizing launcher targets did not prevent this impact. One initial candidate
selected the other launcher handler; even after correcting that selection, the
target-origin capture did not supply the offending launcher as a reachable target
before the hit. This does not establish that it is generally invulnerable or
unshootable. The successful alternative leaves Gunner engagement unchanged and
alters only the Pilot's candidate path.

The session-local path generator tested bounded offsets against the decoded
collision mesh with the existing 240-unit swept-clearance check. Horizontal
offsets of either 512 units and a positive-Y offset of 384 units were rejected.
A negative-Y offset of **384 units** passed: it ramps in smoothly over local
Z=124000–128000, holds through 134000, and returns to the original course by
138000. The follower tracks this path through ordinary calibrated Pilot inputs;
there are no shield, time, projectile, collision or game-state writes.

The gameplay assertion checks the ROM's actual collision callbacks, not just the
offline mesh estimate. It requires at least seven shots from this exact launcher,
zero large-projectile impacts throughout the run, no terrain hits in the modified
124000–138000 interval, shield at least 832 at 135000, and live-shield progress
past 150000. The original 130000 engagement assertions also remain enabled.
Two complete runs must produce byte-identical telemetry and per-frame pose/input/
shield hashes. Removing only the path offset is the negative control: the same
launcher again produces the frame-12537 impact and the avoidance assertion fails.

With the dodge, the ship retains shield **832** through the former impact and the
135000 checkpoint, and reaches maximum live-shield local Z=**161199.00**.
The volley still fires; it has been avoided, not disabled. Checkpoint screenshots
also confirm continued trench flight. Sampled projectile-centre distances are
diagnostic only, not a continuous swept-collision proof.

This does not solve the rest of the course. The fixed hazard at `0x0e3666` still
deducts 128 shield units at frame 12644, followed by the first later terrain hit
at 12759, beyond the modified interval. The run eventually fails at 13568 without
completing the second objective. The probe, path generator, repeatable
`test-swa-stage2-projectile` session make target, baseline, rejected candidates,
negative control and verified evidence are preserved outside the worktree.
The ordinary sound-enabled progression regression still matches interpreter,
silent and native execution; the shared production driver remains unchanged.

### Avoiding the fixed hazard at frame 12644

The next shield deduction comes from object `0x405c40`, updated by `0x0e354c`,
at world `(-280576, -60745, 522752)`: local `(1024, -4096, 138752)`.
It is a fixed expanding hazard, not another launcher projectile. Its expansion
phase byte at `+0x42` is 2 and its current and maximum radius words at
`+0x38/+0x3a` are both 768 at impact.

The ROM's collision branch at `0x0e3600` measures distance in the X/Z plane
against **512**, then converts the absolute Y difference to an integer and
compares it against the **current radius**. The previous description had these
dimensions reversed; it is corrected above. At gameplay frame 12644, the old
launcher-dodge route places the ship at approximately
`(-280582.62, -61464.33, 522260.69)`. Horizontal distance is about 491 units and
vertical separation is only 719.33, so both tests pass. The damage call through
`0x0e365b`, returning to `0x0e3666`, deducts 128 shield units: 832 becomes 704.

Read-only snapshots immediately before and after that call show unchanged ship
position and angle bytes. The branch sets the ship's temporary invulnerability
word to `0x1e01`; it does not directly knock the ship away. This rules out an
immediate positional/rotational kick, not every possible later effect of damage.
Avoiding this hazard also does not by itself remove the subsequent terrain hits.

The successful session-local adjustment adds another **384-unit negative-Y
offset** to the already verified launcher-dodge course. A smooth ramp starts at
local Z=135000 and reaches the full offset at 138000, holds through 139000, and
returns to the previous course by 142000. The modified segments pass the same
240-unit swept mesh-clearance check. Larger vertical and horizontal candidates
were rejected by that check. A smaller 192-unit descent also avoided the hazard,
but its full run reached only 156260.81 units with live shields, so the 384-unit
candidate was retained. Gunner engagement and all firing inputs are unchanged.

The new regression observes the exact hazard at seven update samples inside the
512-unit horizontal collision window, with its radius fully expanded to 768.
The minimum sampled vertical separation is **1119.35** units; the actual ROM
collision callback records **zero impacts** from this hazard throughout the run.
These sampled distances supplement, rather than replace, the collision checks.

| Measurement | Launcher dodge only | With fixed-hazard dodge |
|---|---|---|
| Shield at local Z=140000 | 704 | **832** |
| Fixed-hazard impacts | 1, at frame 12644 | **0** |
| Terrain hits in the modified 135000–142000 interval | 0 | **0** |
| Maximum live-shield local Z | 161199.00 | **162800.75** |

The existing engagement and launcher-volley assertions still pass: the identified
launcher fires its seven-shot volley and no large projectile hits. Two complete
hazard-dodge runs have byte-identical telemetry and hash `f1db41bef0a9c43b`.
The negative control removes only this additional offset, restores the original
frame-12644 hazard hit with unchanged pose and shield 704, and correctly fails the
new avoidance assertion. The session make targets
`test-swa-stage2-hazard` and `test-swa-stage2-hazard-negative`, path generator,
courses, traces, disassembly and screenshots are preserved outside the worktree.
The ordinary progression test still matches interpreter, silent and sound-enabled
native execution. There are no ROM, shield, timer, collision or game-state patches.

This is not yet a clean passage to 150000. The first later terrain hit is at
frame 12737, and ten terrain callbacks occur between local Z=142000 and 150000.
The ship reaches 150023.56 with shield 640 but eventually fails at frame 13636.
The next separate problem is the follower's tracking through that later
constriction, not the now-avoided fixed hazard. The shared production driver
remains unchanged.

### Clearing the frame-12737 terrain collision and handing over to a human

The first terrain hit after the fixed-hazard dodge is a real ceiling intersection,
not a wing-footprint guess. At frame 12737, the ROM's terrain query addresses mesh
`0x84c` and moves from local-to-cell Y=-5128.86 to -5105.82, crossing its Y=-5120
plane. The follower has begun climbing because its 2000-unit lookahead points at
a higher part of the planned path. Reducing lookahead alone, slowing the throttle,
and adding pitch-lag compensation did not establish a clean passage; some also
introduced a previously avoided turret-bullet hit. Those experiments were rejected.

Inspection of the supposedly clear path exposed two defects in the **session-local
offline planner**, not changes needed to the game's collision execution:

- A triangle stored as a quad with a repeated vertex has a zero-length edge.
  Counting its zero determinant as a positive sign rejected otherwise entirely
  negative-winding interior intersections. The original planned climb from
  `(-1280, -5200, 144640)` to `(-1280, -5072, 145152)` actually crosses a
  repeated-vertex ceiling triangle in mesh `0x84b`.
- Five parallel swept lines do not prove clearance around their centre. A centre
  line and its offset can remain on opposite sides of a sidewall for the entire
  segment without either line crossing it.

The checker now accepts either consistent nonzero sign while treating zero edges
as neutral. It also probes radial centre-to-offset segments at each endpoint and
the midpoint, in addition to the parallel sweeps. ROM-backed Python regressions
cover the missed triangle and a sidewall at `(-512, -6016, 145152)`. These are
conservative sampled checks, not a general continuous swept-volume proof; the
actual game's collision callbacks remain the gameplay acceptance test.

A bounded local planner regenerates the corridor from local Z=139520 to 160000
with 320-unit clearance samples, passing lower through the constriction instead
of attempting the false ceiling opening. The earlier path is preserved. Beyond
160000 it holds the final lane/altitude without claiming that unplanned tail is
safe. The successful run uses the **unchanged** calibrated Pilot follower and
Gunner engagement; no precision-controller or slower-throttle experiment is enabled.

| Check | Old hazard-dodge route | Corrected corridor |
|---|---|---|
| Original terrain hit | Frame 12737, mesh `0x84c` | No hit at that frame |
| Terrain callbacks in local Z=140000–150000 | Nonzero | **258 queries, zero hits** |
| Shield at local Z=150000 | 640 | **832** |
| Maximum live-shield local Z | 162800.75 | **174637.12** |

The new session regression requires that exact zero-hit interval, active terrain
queries and shield at least 832 at 150000, as well as all previous engagement,
fixed-hazard and launcher-volley checks. Two complete runs have byte-identical
telemetry, identical exported input recordings and hash `9d6f8542a701766a`.
The old course is an expected-failure control: it reproduces the frame-12737
intersection and fails the passage assertion. The session targets are
`test-swa-stage2-terrain` and `test-swa-stage2-terrain-negative`. The first later
terrain collision is now frame 12973, beyond the 160000 planning boundary; the
run eventually fails at 13902. This still does not complete the second objective.

For human investigation, the probe now records the entire cabinet-input prefix,
including the real Test/Service EASY setup. The desktop host's experimental
`--replay-inputs` option executes that prefix from a cold boot, without rendering
or frame pacing, and pauses for a manual handoff. The current
`build/swa-trench.inputs` stops after gameplay frame **12670**, or **16600 machine
frames**, with shield 832 before the constriction. Both native and interpreter
hosts verify its battery/work-RAM hash `c16a83c62483b8db` in about 13–14 seconds.

Pressing P resumes with the existing keyboard/gamepad controls for both seats.
The first live-input sample is neutral with no buttons held, confirming that
recorded steering and firing no longer drive the game. Desktop trace assertions
check that no game frame advances while paused, then frames advance after P.
A deliberately bad checksum refuses handoff. Replay mode skips existing
battery/EEPROM saves and suppresses saves/settings writes even after manual play;
before/after file checks also pass with the host test's `M1_SAVE` enabled.
Relaunching the command retries from the same phase; F3 remains an ordinary reset.
This replays real inputs, not a partial RAM snapshot or forced game state.

Manual play can be kept with `--record-inputs FILE`, valid only with
`--replay-inputs`. Each live frame's cabinet inputs are captured at the same
point the replayed rows are applied: after the host has read the controls and
immediately before the frame runs. That point is shared by paced frames,
run-ahead frames and Tab fast-forward. The file holds the prefix plus those live
rows and the RAM hash after the last one. It is written on P (pause), quit, and
a reset, which ends the recording. The output name must be new: a file that is
already there is refused at launch, after a pause had once written over a
checkpoint the player meant to keep. A hidden 578-live-frame recording replays to
its hash `5b97ea5c5f687609` on both native and interpreter hosts, so a player's
run becomes a new, verifiable handoff point.

From that handoff a human player completed the trench objective. Replaying the
recording, the shield fell from 832 to 576 about a third of a second after the
handoff, through `0x0c7f33` (a moving collision sphere such as a projectile), then three
`c736b` hits followed. Subsequence 5 became 6 at machine frame 17,961, near trench
Z≈576,500, with no fire button held in the preceding six seconds; this suggests
reaching the trench's end completes it, though the ROM condition is not yet traced.
The next stage began at 19,394 and its flight at 22,016. A second recording
continued from there. Two `0x0c7f33` moving-collision hits at 22,330 (384→1) and
24,174 ended in the continue offer at 24,644. These were not surface collisions:
the ship was near or at Y=2000, the highest altitude it reached in that stage. A third recording took the continue;
it restarts that stage with shield 1792 and the score reset, after its briefing
(subsequence 1→2→3). Its flight took eight more `0x0c7f33` hits, again mostly at
Y=2000, before the next continue offer.

Further attempts at that stage ended the same way, once with the timer at zero and
256 shield left. Its briefing sets the objective: 24 TIE fighters in 200 seconds
(6015 in the game's 1/30 s units); that run destroyed 18. Ground targets add score but
not to the count, and no RAM counter of the TIEs left was found. The difficulty was
already at its easiest. Since a cabinet has two seats, a Gunner assist was added
(`src/games/swa/gunner_assist.h`). Native code skips the interpreter's instruction
hooks, so it reads only RAM, with `peek16`, which never triggers watch hooks:
- the camera's rotation, nine floats stored column by column at `0x40f570`, and the
  coming frame's eye at `0x40f700`, both fitted against the interpreter's projected
  objects;
- the shootable objects' list, from `0x40ed04` up to the pointer at `0x40ed00`. Each
  entry has its world position at +0x0c and its handler at +0x24. The list also
  holds the surface's static guns and towers (handlers such as `e0f62` and `e161a`)
  alongside the flying ones (`cc9f9`, `ccfde`, `cb2a8`, `cbd69`, `cc3a0`). The assist
  therefore aims only at entries whose position changed within the last second.

The nearest moving target within 500–20,000 units of view depth is projected onto
the Gunner stick: `127 - 141.8·x/z` and `127 + 215·y/z`, the reticle moving 1.41 and
0.93 pixels per step, inverted. The laser is held while a target is in reach. It
writes only the analog channels and the I/O bits, before the frame is captured, so
recordings hold its inputs. Replaying the continued attempt with PILOT & GUNNER
kept on the mode menu and the assist on, the stage objective completed at frame
34,742 (subsequence 3→4→5, time bonus), with 1,536 shield at 38,400. The same run
without it died at 37,211. `--replay-until N` hands over after a recording's first N
frames, so a player can rewind to before a mistake; replayed prefixes are exact by
determinism. A run that used it and the assist (30,000 frames replayed, 29,464 live)
verified on replay with the assist off.

With those, a human player finished the game. Phase 3 completed with the assist
at 31,872 frames. The Death Star stage that follows starts with a surface trench,
then a tunnel whose walls and fins cost 64 shield on contact. The ship can stay
wedged against a fin and take one such hit every 60 frames; the collision runs on
the TGP's own program, so this is taken to be the original behaviour. The tunnel
ends at shooting rings guarding the reactor. One attempt died there and took the
game's continue, which restarts the stage with shield 1792 and 200 s. The reactor
fell at frame 54,561 (subsequence 7→8), followed by the escape, the Death Star's
explosion and the "Congratulations!" ending. That cold-boot recording, 57,549
frames with RAM hash `1e390d36a3331dbe`, replays exactly. It used only cabinet
inputs, with no RAM writes or cheats.

That recording, of which the earlier ones are exact prefixes, is committed as
`tests/games/swa/recordings/manual-trench-to-continue.inputs`; it was the
continued attempt's 38,123 frames when last replaced. Each replacement was an
exact extension of the previous file, so earlier checkpoints remain asserted. `test-swa-recording` replays it on the
interpreter silently and on native code with sound. It asserts the three handoff
checksums and the exact list of sequence/subsequence/shield changes from the
trench handoff on. Its first native run fell back to the interpreter 1,569 times:
the scripts never reached the trench's or next stage's code. The same inputs
became SWA's `recording` scenario for `model1cov` and both lockstep tools. Coverage
plus two runtime-entry passes, using the shipped map as a hint so no entry was
lost, added 101 entries and 1,313 edges, removed none, and left zero fallbacks.
The continued attempt then fell back 62 times; one more coverage pass added 3
entries and 338 edges. Since the recording is 38,123 frames, SWA's coverage and
lockstep lengths became 38,400 for all six scenarios.

The finished game's recording shares the first one's inputs up to the continue offer at 24,755,
then takes a different continue; the later handoffs it was played from (44,637 and 50,523) are
exact prefixes of it too. It is committed as
`tests/games/swa/recordings/manual-complete-game.inputs`, and `test-swa-recording` replays both
recordings. On the interpreter its six handoff checksums and 72 game-state changes matched at the
first try. Natively it fell back 7,476 times, from `0c8dce` on: phase 3's completion, the Death
Star and the ending had never been recompiled. A `complete` coverage scenario replays it for
57,600 frames (`swa_COV_FRAMES_complete`; the Makefile's coverage rule takes a per-scenario
length). Four regenerations, each adding the runtime entries the last run noted (2,448, then 144,
then 7,489 as newly native callers reached further, then 2), left zero fallbacks. The map grew
from 14,420 entries and edges to 16,764 (1,524 functions). The same scenario was then added
to both lockstep tools at its own length (`swa_LOCK_FRAMES_complete`), alongside the six
38,400-frame scenarios. Native code and the generated C++ were identical to the interpreter
through all 57,600 frames, so the Death Star stage and the ending are compared frame by frame.

The host/parser tests, ordinary desktop-startup smoke test, SWA controls test,
gamepad test and sound-enabled progression regression pass. The latter still
matches interpreter, silent and native execution. Evidence, rejected candidates,
corrected planner and recording are preserved in the session; only the gated
replay facility is added to the desktop host. Production scripted progression
and the game's collision emulation remain unchanged.

### The name-entry priority bug scripts did not notice

A manual screenshot showed the rotating yellow name-entry letters broken into fragments over
the background photograph. The renderer's above-HUD pass (display-list command `0x41`) used a
brightness mask made from the whole composited picture. That included the photograph: bright
background pixels were incorrectly restored over foreground letters, while dark areas let them
through. A gameplay-state test could pass with that picture.

The mask now samples only the composited category-1 HUD tile layers (7, 5, 3 and 1). Bright HUD
features still mask foreground polygons, preserving cockpit struts and radar lines; the photograph
and ordinary 3D scene cannot. This fixes the mask's source without claiming the remaining
brightness-based rule is a hardware-accurate priority model.

The reproduced name-entry frame regained 3,802 pixels, and a sampled gameplay/cockpit frame was
pixel-identical before and after. Synthetic tests cover bright backgrounds, bright HUD features
and dark HUD pixels at 1x/2x and 4:3/16:9. The ROM-backed test reaches real name entry at frame
15750 and checks at 1x and 2x that the photograph does not mask its yellow letters. SWA, VR and
VF gameplay regressions passed, and the desktop hosts were rebuilt.

### SWA's model detail (LOD)

Display > LOD defaults to Off and persists as `lod = off`, as in VR. Session probes that logged
the display-list objects while the camera approached showed ship and scenery models stepping
through up to five versions with distance. Three drawing routines choose them the same way: TGP
command `0x22` returns a distance, read by `in.w [FP], R0` at `0CDFD8`, `0D1D38` and `0E7FD3`;
anything above `0x6FFF` is culled; otherwise the value shifted right by 5 indexes the byte table
at `23FE6E` (level 0 below `0x180`, 1 from `0x180`, 2 from `0x2A0`, 3 from `0x460`, 4 from
`0x700`), and the level picks an entry in the object's per-type model table at `CA81E`.

With LOD off, `copro_result` returns 0 for an in-range result read at those three addresses, so
the routine takes level 0, the nearest and most detailed model. Out-of-range values still cull,
the visibility test (command `0x32`) is untouched, and the distance is not stored: only the
display-list entry changes. A list entry names a model rather than copying its polygons, and the
renderer has no polygon cap, so unlike VR there is no submission budget to bypass.

Star Destroyers choose by rank instead, and that choice is kept. `0DBFF6` sorts them by distance
and stores each one's level in `3A[object]` from the byte table at `DC0C2`: the nearest gets -1
(the near model, with separately drawn hull parts), the next two 0, the rest 2, and `7F` hides
one. The first three also join a list at `6D80` the game uses, so the stored byte has to stay.
A read hook for 8- and 16-bit data reads by a range of instructions changes only what the
drawing routine reads at `0DC336` (`movz.bw 3A[R20], R17`): -1 unless the byte is `7F`. The
routine leaves the level in R17 for `DCE13`, which counts down the near Star Destroyer's 14 turret
timers and fires their shots only for -1. For a Star Destroyer drawn near only by this setting,
the hook makes the turret enable mask, read at `0DCE68` (`and.h 44[R20], R0`), read all set:
the game's own path for a disabled turret, which writes nothing. Each hooked read must be the
operand itself (`R20` plus the field's offset): an interrupt taken at the instruction reads its
vector with the same PC, and changing that read jumped the CPU into the program ROM's data.

The same routine then gives every Star Destroyer level 2 while the game's mode byte `7009[R25]`
is 2. That mode covers the attract mode's scenes, including the start of its X-wing demonstration,
so with only the hook above those Star Destroyers stayed simple. With LOD off, the routine's read
of the byte at `0DC341` (`cmp.b #2, 7009[R25]`) reads 0. The turret mask also reads all set in that
mode, because the game never runs the turrets there.

The large Star Destroyers of the fleet that `0D6540` draws (in the attract mode, and the one
`0EEC62` sets up) use a third scheme. Two TGP results, shifted right by 15 and capped at 3, pick an
entry in the table at `D6E12`. The routine stores the entry in the object: the model at `2[R20]`
and its data at `6[R20]`. `C1869` then draws it. The far entry is `23C01A`/`53698` (29 polygons)
and the near one `23C016`/`5360F` (197). One ship of the fleet, the one whose index matches
(`D662B`), is drawn in full instead: its stern `23C022`/`53777` (1,237 polygons, with the lit
engines) and then its hull `23C01E`/`536AD` (305), with the same matrix. The near entry was still
much plainer than that ship, which is what the third-person asteroid field of the attract mode
showed (from frame 33,300), its big Star Destroyers next to the X-wing.

With LOD off every fleet ship is drawn as that full ship. The object keeps what the game stored.
Only `C1869`'s 32-bit reads of those two fields, at `0C18AF` and `0C18AA`, return the hull
instead of either entry. This uses the existing `read32_value` hook, over RAM A, where the
objects are. `matrix_objects` then adds the stern to that matrix command, written at `0C18C1`,
as an extra drawn with the command's own matrix, so smooth motion moves it with the hull. All four
models share one frame: the three hulls span about ±3,050 in X and −5,150 to 4,900 in Z, and the
stern the rear of that, Z −5,120 to −3,951.

The game logic is unchanged, but its timing is not quite: more models take the CPU longer, so
the point within the game's update where a frame ends can move. At about one frame end in a
hundred where Star Destroyers are on screen, some object bytes still hold their previous values,
and the stack and the display list's end pointer differ more often. Each difference is gone by
the next frame end. No difference persisted in the attract mode or in either recording, through
the whole game. A session probe also compared the game RAM (without the stack and the end
pointer) each time the main loop reached its wait for the next frame (`0C067C`), with LOD on
and off. All 5,900 such points in 12,000 attract-mode frames matched. Input replay, and recording from it, therefore use the arcade's models: a
recording's RAM checksum covers the stack.

`make test-swa-recording` replays both human recordings on the interpreter with arcade LOD and on
native code with LOD off. Every game-state change matches at the same frame, the interpreter's RAM
checksums match exactly, and native code's game RAM (all but the stack and the display list's end)
matches the interpreter's at each checkpoint. About 17,500 detail results are replaced on the
native run, and Star Destroyers are drawn near about 8,850 times.

The Death Star's surface has its own distant detail, which the hooks above do not reach: of the
four cell layers described under the draw distance below, the two farther ones read a coarse map
(`B40AE`, cells of `1 << 12`, mask `0xF`) instead of the fine one (`B0962`, cells of `1 << 11`, mask
`0x1F`). A session probe found that each coarse cell's model is a simpler version of exactly the 2 x 2
fine cells it covers (fine cells 2x and 2x + 1 by 2z and 2z + 1). The coarse cell's centre sits half a
fine cell past theirs. With LOD off, `matrix_objects` attaches those four fine models, at their
offsets and turns, to each coarse cell's matrix command at `0EADAE`. The `object` hook then leaves
out the coarse map's own models, which nothing else draws: in the attract mode's surface demo the
probe counted 92,624 coarse cells replaced and the same number of coarse models left out. Draw
distance Full's added cells are coarse cells too, so with LOD off they get their fine cells
in the same way. This is renderer-only, like the draw distance. The whole-game recording's native
run gives about 1.2 million coarse cells their fine cells.

The second attract demo's globe approach is separate from those surface layers. `D558C` draws
three complete globe components (`23B682`, `23B686`, `23B68A`, 1,680 polygons in total); the
script later calls `D55FA`, which replaces them with smaller approach patches (`23B68E`,
`23B692`, `23B696`, 584 polygons). These share the globe's coordinates and translation, but
cover less of its surface. With LOD off, the same operand-specific `C1869` read hooks used
for the fleet retain the complete components and their matching colour tables (`44F9F`,
`450DA`, `451A7`) instead of the patches' tables (`451A8`, `45224`, `452A0`). The script,
camera, trench geometry and object RAM are unchanged. LOD on retains the original swap,
independently of the draw-distance setting. The profile test checks all six replacements
with both settings; `test-swa-wrap` checks the actual submitted models and colour tables
through the second demo on the interpreter and native backend.

SWA's widescreen keeps one attract screen 4:3, the music credits. The opening's cruiser chase and
crawl (sequence 2, subsequence 2) are 3D and open out like the demos. Every few attract loops the asteroid demo's third-person ending (sequence 3,
subsequence 3) squeezes the 3D into a panel on the left and scrolls the Star Wars logo and the
song list on the right. The game draws that text in the same tile maps it also draws opaque,
and widescreen stretches opaque layers across the sides. In 16:9 each line then appeared
twice at two scales. The byte at `0x40f783` becomes 1 when this ending starts and stays set until
the next demo, and it is 0 in every other 3/3, so that sequence with this flag set is drawn 4:3.
The profile test checks the decision.

The cockpit is a 2D tile picture: tilemap 1's priority layer (layer 3), codes `0x2000`-`0x22ff`,
the same in every stage, and the only thing that tilemap shows. It shakes by scrolling and tile
swaps. Only its middle 496 columns exist, so in widescreen it ended at the old screen edges. With
Display > Widescreen cockpit On (`wide_cockpit = on`, the default), the layer cache calls the
game's `layer_sides` hook after drawing a layer. When at least four tile rows at each 4:3 edge
hold cockpit codes, `continue_sides` fills the extra columns. For each edge row it block-matches
the edge column against the column 12 pixels inwards to find the slope of the line crossing
there. Rows of even colour take the slope interpolated between the nearest measured rows. Each
column further out is then the edge column skewed along those slopes, so the diagonal canopy
struts and the steeper console lines carry on instead of stretching. The generated sides use
vertical area coverage at four horizontal subpixel positions over a quarter-pixel footprint,
keeping the filtering light to match the original cockpit's sharpness while smoothing sloped colour boundaries
and transparent edges without changing the original 496 columns. Coverage uses the compositor's
inverse alpha, so transparent edges blend over the scene instead of acquiring black fringes;
the CPU's whole-picture and parts paths preserve the same coverage as GPU composition.
Layers filled this way skip
the edge-colour "curtain" that otherwise fills the sides of wide opaque rows. The profile test
continues a synthetic diagonal band.

SWA's other 2D art is not stretched either. The engine stretches opaque tile layers (VF's sky
backdrop) across a widescreen picture, which in SWA's attract mode widened the EPA and FBI notices,
the Rankings photo and the cockpit's Caution panel. SWA's video traits set
`stretch_backdrops = false`, so its opaque layers 4 and 6 draw 1:1. `fill_backdrop_sides` gives
each side the colour of the layer's 4:3 edge column when that column is one colour (the notices'
plain backgrounds, space), and black where art reaches the edge (the Rankings photo). The
edge-colour curtain is skipped for opaque layers. Only the cockpit is extended, as above.

The opening starfield, behind "A long time ago…" and the crawl, is opaque layer 4 too. It is
nearly all black, but its edge column holds the odd star, so it fell to the black fill and the stars
stopped at the 4:3 edges. When at least 99% of a layer's middle is one colour, `fill_backdrop_sides`
now draws the layer again with `segas24_tile::draw_wide`, which carries on into the sides from the
same scrolling map, and uses those sides when they are mostly that colour too (art reaching the edge
still gets the plain fill). The starfield uses split mode 2 (ctrl 0x4000): the layer pair sits side
by side as one 1024-pixel strip, split on screen at the scroll value. `draw_wide` used to hand the
split modes back to the 4:3 `draw()`. `draw_wide_split` now widens them: column x reads strip column
(x − h) & 1023, with the first map in the strip's top half. Mode 1, which picks the map by row, just
wraps the 512-pixel map.

Wing War's "Take control!" screen also uses this black fill path. Its opaque sky layer 4 is plain
blue except for a black strip at rows 160–200 behind the flashing label, and the label's letters
sit inside that strip. While the label was on, the edge column was no longer one colour, so both
sides went black from top to bottom, sky included. `fill_backdrop_sides` now also checks for plain
bands: both edge columns match row for row, and every run of one colour is at least 8 rows tall. In
that case each row continues in its edge colour, so only the strip is black across the sides. Art
reaching the edges changes colour too often to pass, so it still gets the black fill. The Wing War
sky test checks both cases on a synthetic layer.

When the player's ship is hit, SWA flashes the screen with a stippled direct (2D) polygon spanning
exactly the arcade's 496 columns, so in widescreen the flash stopped at the 4:3 edges. In a wide
frame, `widen_direct` moves the edge points of any direct polygon that reaches both 4:3 edges out
to the wide picture's edges. A recorded complete game draws no other direct polygon across the
whole width; the gunner panels that touch only the left edge stay where they are. The Model 1
video test checks both cases and 4:3 frames.

Hyperspace (the jump before a stage, TIME 200) ends with white streaks that, in widescreen, filled
only the 4:3 middle while the blue tunnel reached the edges. The streaks are not culled. `0C5775`
draws them itself, one line-cluster model (polygon data `10884FB`) under each cell of a fixed
12 × 10 grid. The loop translates the TGP's matrix by the next (x, y) step from the table at
`26D5F5` and writes the object with `0C18C7`. The grid's cells are 45 units apart and reach
±247.5 in x and ±202.5 in y, which is exactly the 4:3 view. Its first 20 cells are the two side
columns, left and right in turn. In a wide frame, `wide_streaks` gives each side-column cell (at
the matrix write `0C191B`, called from `0C57D6`) more copies of the same model 45, 90, … units
further out. It adds as many as the extra width needs; the streaks' screen reach grows with their x.
They are renderer-only extras of that cell's matrix, so they move with it in the blended (60/120 FPS)
pictures. `--swa-wide-hyperspace` (also part of `--swa-ships`) renders that hyperspace at 21:9 at
quarter steps and requires streaks at both sides in every picture. It finds at least 23,700 white
pixels per side with the change and about 2,600 (only the canopy struts) without it.

The blue tunnel before the streaks moved strangely at 60/120 FPS. It is 6 rings of 3 copies of one
model (`108813E`), all 18 in one run of slots. The 3 pieces of a ring share one position and differ
only in their turn about the view axis. Runs of copies pair by the least total move, and that was
measured on positions alone, so within a ring the pairing was a tie. A piece could pair with its
neighbour about 60° round: it swirled towards that one's angle in the pictures between, or the
sharp turn left it unblended and it jumped while the rest glided (4 of the 18 at frame 6620). The
pairing cost now adds a tie-breaking 0.001 × the difference of the two matrices' axes, so each
piece pairs with the copy turned least from it; copies apart in place still pair as before.

The game decides what to draw with the TGP's view test: command 0x31 sets its extents (two
distances, then right, left, top and bottom in screen pixels: 50, 50, 248, -248, 192, -192 from
`0D7BC0`, `C2ADA` and `CADDD`) and each 0x32 (an object's position and radius) returns its
distance, or -1/-2 when it is out of view. Every routine skips drawing an object that fails, so in
widescreen asteroids, TIE fighters, lasers, turrets and towers were missing from the sides and
popped in at the old 4:3 edges whenever the camera turned. The `copro_write` hook sees each word
the V60 writes to the TGP; in a wide frame SWA's widens 0x31's ±248 to ±(248 + extra pixels each
side). `0D7B85`'s narrow ±20 view, a test of its own, is left alone. The same result also gates
behaviour (turrets and fighters act only on screen), so enemies in the sides now behave as on
screen: the Death Star demo plays out slightly differently from 4:3, and an input recording made
at one width can desync at another. Rendering the culled objects alone would need each of the
dozens of drawing routines handled separately.

The Death Star's surface does not use the view test: each of its four layers draws a fixed list of
cells per heading (one of 32, 11.25° apart; see the draw distance below), and the lists span only
the 4:3 view, about 45–60° wide. In widescreen the buildings beside the camera popped in and out
at the edges as the heading changed. `side_cells` collects the cells of every heading's lists (each
layer only as far out as its own list reaches) that the current heading's lists don't draw, and
the renderer draws them as extras of the surface's matrices, each in the band they belong to.
Coarse and fine cells must not overlap: the fine centre is always twice the coarse one, so a coarse
cell stands for fine cells 2x, 2x + 1 by 2z, 2z + 1. A coarse cell part of which the heading
already draws in fine cells is added as its missing fine cells, and a fine cell whose coarse cell
is drawn is dropped. Each extra carries its model's bounds, so the renderer culls those outside
the wide view. With Full, the far cells come from the heading's list plus those
`side_headings` (1 in 16:9, 2 in 21:9) either side. The sets are cached per list table, heading
and setting; 4:3 frames draw nothing extra.

### SWA's draw distance

Display > Draw distance defaults to Full and persists as `draw_distance = extended` (or
`arcade`), the same key and values as VR's. Distant ships are not the limit: the distance cull
above (`0x6FFF`) never fires in the attract mode and fires about 1.5 times a frame over the Death
Star. The renderer has no far clip either. What ends the view is the Death Star's surface, the
only scenery drawn with a fixed reach.

`0EAA2D` draws the surface in four layers of square cells around the camera's cell. Each call
to `0EACBD` passes a band light-scale table in R28 (`99BE0`, `99C20`, `99C60`, `99CA0`). The
setup at `0EAE46` takes a cell map (R10), its mask and row shift (R4, R7) and the cell shift
(R6) from the table at `E9816`, and picks R19, the cell list for the heading (`1A[R20]`, 0 to 31)
in a table chosen by the camera's height. A list is a band count, then per band a cell count
and signed `(dx, dz)` byte pairs. A cell's map record starts with its type: 0 (flat), or 3 (turned
by the angle that follows), then texture and polygon words. The cell's matrix command is written at
`0EADAE`. After each band, `0EAE2D`-`35` read a light vector from the TGP that the band's scale
has multiplied. The farthest layer ends about 9 cells out, where flat ground meets space. Its
scales fall from 0.65 to 0, so its last bands are drawn unlit and flat grey.

Full changes only what is drawn:

- At `0EADAE`, for the far layer's first flat cell, `matrix_objects` attaches the map's cells
  past the list's reach, out to 18 cells. They are kept within the list's own direction (its
  mean, plus the widest spread and a margin of 0.7 cells), nearest first. Each is the cell's map
  model, under that cell's matrix composed with a translation by whole cells (`<< R6`) and the
  turn of a type-3 cell. The cells are cached per list.
- `copro_result` replaces a band's light vector at `0EAE2D`-`35` when its scale is below 0.45.
  The replacement is the direction the near bands gave, at 0.45.

A session probe compared every far-layer cell the game drew over the whole-game recording's
surface (243,000 cells) with its first flat cell's matrix composed this way. All matched within
`1e-6` relative error, and none of the added cells repeats a cell the game drew. The added
cells sort with the game's own by depth. The Death Star's body behind them (polygon data
`11EDC25`, from z 128,000) and the walls and trenches in front of them order correctly in the
whole-frame and the blended (60/120 FPS) pictures.

No game RAM changes. The light values and the added cells reach only the display list and the
renderer, so replays keep the player's choice. `make test-swa-recording` runs the native replays
of both recordings with Full, and every game RAM check matches the interpreter's arcade run.
It adds about 860,000 cells over the whole game and lights about 17,900 far bands.
`make test-swa-profile` checks the added-cell selection without the ROM.

The Super Star Destroyer stage's open trench, before the tunnel, was left out at first. Arcade and
Full gave pixel-identical pictures, ending against black about 33,000-36,000 units ahead. Tracing
the display-list writes showed that its scenery does not come from `0EAA2D`. `0EB028` calls a copy
of it, `0EB0F8`, four times (R28 again `99BE0`-`99CA0`). The setup at `0EB245` reads each layer's
cell shift, row shift, width (R8) and length (R9) from records at `0EB9C2`. The heading lists have
the same format. The differences are:

- the map is finite: cells with x or z outside the width or length are skipped, and nothing wraps;
- there are five cell types: 0 plain, 1 turned, 2 raised, 3 raised and turned, and 4 at the
  height in `7730[R25]`;
- there are no band light reads.

Its far layer is 2 cells wide and 56 long, at 4,096 units per cell. Full now attaches the cells
past that layer's list at its matrix write `0EB1EB`, from the far layer's first plain cell. It
uses the same out-to-18-cells, within-direction selection as the Death Star, and places raised
cells at their height. The added cells are the structures the game itself draws further along the
trench once it gets near; inside the tunnel its walls hide them. `--swa-destroyer-distance`
(also part of `--swa-tunnel`) runs the recording through TIME 155-138. It requires no cells added
with Arcade, more than 1,000 with Full, and more scenery around the vanishing point; with the hook
removed, Full matched Arcade exactly and the test failed.

#### The asteroid field

The asteroid field repeats every 131,072 units in X, and in Z while `77C4[R25]` bit 15 is set
(the attract mode from frame 6969 on). The game keeps one copy of each object in the period
around the camera (`7724`/`7728`, or a fixed point before mode 3):
- The asteroid handlers `DB200`/`DB502` rebuild C/14 from 30/34 every frame.
- The manager `DBEDC` does the same for the Star Destroyers (`DD612`). It does this only while
  its `30[R20]` and `77C4` share a bit, read at `0DBEE0`, and the mode `7009` is below 4.

The game then culls each object against the view with TGP command 0x32. Asteroids use radius
1,024, read at `0DB278`, `0DB3C6`, `0DB574` and `0DB672`. Star Destroyers use radius 8,000,
read at `0DBF96`; a culled one gets `48[obj]` = −1, so its detail byte is 7F and it is not
drawn. This causes two kinds of pop-in:
- An object leaving the box behind the camera reappears a period away in front of it, about
  65,000 units out, in a single frame.
- A Star Destroyer is far bigger than 8,000 units, so one entering from a screen edge is culled
  while part of it is already in view (frames 8008 and 8690 of the attract mode, for example).

Full draws, in the renderer only, every repeating object within 262,144 units (2 periods) of
the camera:
- **Drawn objects.** At each repeating object's matrix command (`0C18C1`, `0C191B`, `0C1995`,
  `0C1A12`, `0C1AE6`, the bare `0C1A63`) and each model `C199B`/`C1A69` adds to it, the new
  model is copied to its other periods. Each copy is translated by the camera rotation
  (`7570[R25]`) applied to the period offset.
- **Culled objects.** At the view test's negative result, the object is recorded and drawn where
  it is as well as where it repeats:
  - an asteroid with its model (`6[obj]`, `[2[obj]]`) and its rotation, which is TGP 0x15 by
    −`40[obj]` then 0x16 by −`42[obj]`, scaled by `38[obj]`;
  - a Star Destroyer with the camera rotation scaled by 2.48 and the models it was last drawn
    with under its own matrix (`C1A1D`).
  - The view translation is the camera rotation of the position plus the list's view offset.
    That offset is the translation of an asteroid's (`C1869`) or Star Destroyer's own matrix,
    less the camera rotation of that object's position.
- **Parent matrix.** All copies are drawn with the stars' matrix command (model `1F46A4`, written
  at `0C18C1` or `0C1AE6` near the list's end). It is the camera rotation alone, in every list of
  the field. `matrix_objects` names that command, and the list's extras for it are replaced
  whenever more copies arrive.
  - Smooth motion blends that slot with the camera's motion. An earlier version hung copies on
    an asteroid's matrix instead, and the asteroid's tumble, blended between two lists, swung
    copies 100,000 units away visibly.
  - That slot's matrix is only the camera's turn, so each copy's own transform (its place
    relative to the camera) is blended too. Each copy carries a `render_object::key`: its
    source (an attract placement in ROM, or the object when it has none) and its model. Smooth
    motion pairs it with the nearest copy that has the same key in the older list. If that copy
    is more than 60% of its distance away, it's a different repeat and the two aren't paired.
    Before this, copies moved with the camera's turn but not its flight. They stepped about half
    a pixel once per game frame while the game's own objects moved every picture.
- **Fading in.** A copy beyond 196,608 units (1.5 periods) is darkened toward black, to nothing
  at 262,144 (`render_object::fade`, applied to its polygons' colours on the CPU and the GPU).
  With a hard edge instead, a Star Destroyer crossing it popped in about 40 pixels long, and
  edges further out only made the pop smaller at a higher cost.
- **View cone.** A copy whose bounding sphere (its model's farthest vertex, scaled by its
  matrix) lies outside a cone of x/z ±1.5 and y/z ±1 is not drawn. The 4:3 picture spans about
  ±1.24 by ±0.96 (248 and 192 pixels at the view's zoom of 200), so this leaves room for smooth
  motion's turns; in widescreen the x limit grows with the picture (±1.5 × (248 + extra pixels
  each side) / 248: ±2.0 at 16:9, which spans ±1.66). It keeps the cost per picture near the
  1.5-period version's.
- **Before Z folds.** The stage script sets `77C4` to 1 at `C3B05` (mode 2), then to 8001 at
  `C3C51`/`C38C4` (mode 3). Until bit 15 is set, objects fold in X only, so they can be several
  periods from the camera in Z. At the switch (frame 6969 of the attract mode) the game moves
  three Star Destroyers and four asteroids a whole period in Z, one of them to about 2,700 units
  in front of the camera. The renderer starts Z-periodic copies in attract sequence 3/subsequence
  2, before the game sets its Z-wrap bits, and keeps them through sequence 3 so the ships are
  already there when the game folds their positions. The range of periods tried follows each
  object's offset from the camera rather than a fixed ±2.
  Merely enabling copies early was insufficient: the cockpit scene first appears at frame 6072,
  `DBE82` initializes the ships around frame 6097, and their normal drawing does not provide
  cached models until around frame 6140. Waiting for either initialization or cached models
  leaves a visible fleet pop. Before initialization, the renderer reads the seven placements
  directly from the manager's ROM table at `DF2EC`, including `DD550`'s Y offset from `773A`.
  It observes the manager's initialization read at `DBE87` and then uses its initialized ship
  list. Both paths draw the intact models from the same ROM records used by `DC336` and its
  component routines. Their view matrix uses the camera rotation at `7570` and eye at `7700`. This ends when the manager
  starts updating the ships, so the pre-drawn ships are replaced by the normal renderer copies
  without being drawn twice. First-time culled ships can also use those intact models instead
  of waiting for another ship to populate the cache.
- **Small-rock clusters (`DB88C`).** In play, the clusters of small rocks (model `[2[obj]]`,
  data `6[obj]`, at `1F540B` and its LOD models) are a separate, denser field. `DB88C` keeps
  each one in a box around the camera: X is `7724` plus the 15-bit wrap of halfword `30[obj]`
  less it (period 32,768); Y is `7704` plus the 13-bit wrap of halfword `32[obj]` less it
  (period 8,192); Z is `7728` plus the 16-bit wrap of halfword `30[obj]` less it (period
  65,536), only while mode `7009` is below 4. It culls them with TGP 0x32 at radius 2,560, read
  at `0DB927`, and draws them with 0x12, 0x16 by `1C[obj]`, 0x13 by 2.5 and `C1869`. So a
  cluster jumped 32,768 units in X at the 16:9 sides, 65,536 in Z ahead, or 8,192 in Y, often
  only 6,000 to 23,000 units ahead at the top or bottom of the picture. Full copies them like
  the asteroids, in X and Z within 65,536 units (fading from 49,152), and records their culls.
  Repeating them in Y as well filled the sky with columns of clusters, so instead one copy is
  drawn at the opposite Y edge as a cluster nears its ±4,096 limit, fading in over the last
  2,048 units, which takes over where the game's own cluster reappears. A list whose clusters
  are all culled has no drawn object for the view offset; it is then the camera rotation of the
  eye (`7700`) negated, which matches the drawn objects' offset. `cluster_copies` counts them.
- **Asteroid-cluster lead-in (Full only).** The 38 cluster placements at `DF38A` through `DF7B2`
  (exclusive), 28 bytes each, also initialize after the cockpit appears. They are pre-drawn from
  their ROM positions, scale and model before initialization. Reads of the last angular velocity
  at `DB1DD` and `DB46D` associate each placement with its initialized object. From then on, the
  live position and rotation are used; objects whose handlers change are not resurrected.
  Each display list records which clusters were already drawn or culled, so pre-drawing only
  supplies those not yet handled by the normal path.
  The five small-rock clusters follow at `DF7B2` through `DF816` (exclusive), 20 bytes each:
  handler `DB88C`, initializer `DB833`, then X, Y and Z. `DBE82` creates them around frame 6101,
  but `DB88C` first places and draws them at 6142, so without a lead-in they appeared all at once
  70 frames into the scene. Until then each is drawn where `DB88C` will place it (from its X and Y
  low halfwords, the record's or `30`/`32[obj]`), with model `23BEBA`, data `5222B` and its
  repeats, and roll `1C[obj]` once `DB833` has picked one (none before). The initializer's read of
  Z at `DB85B` associates each placement with its object. `DBE82` writes the handler only after
  the initializer, so an object is taken as gone only once it has been seen with `DB88C`. The
  lead-in measures from the eye (`7700`-`7708`), not `7724`/`7728`: in the list that creates the
  clusters those hold other values, which placed them beyond reach for two frames.
  Both fleet and cluster pre-drawing require demo 1 at `7770[R25]`, which `C3828` alternates
  with demo 2. Sequence 3/subsequence 2 alone also identifies the Death Star demo, where these
  ROM placements do not belong. Changing demos clears the latch and cluster associations.
  The prefetch latch is disabled in Arcade, and all added copies, pre-drawing and distance fading
  pass through the Full-only matrix callback. Arcade retains the original visibility timing.
- **Full-detail rendering cost.** Removing pop-in exposes many complete ship models at once.
  Copied models cache their vertex bounds; the renderer tests their tight component boxes against
  the actual, possibly interpolated viewport. Fully clipped objects and polygons skip shading,
  while still updating the arcade's shared sort-depth register. Within
  one extras batch, copies with identical models, materials and rotations reuse polygon colours;
  distance fade still applies separately. Per-object effects bypass this colour cache. The cache
  is cleared between batches so changes to the light, palette and interpolation cannot leak.
  Fully inside copied polygons bypass recursive clipping, and cached colours also bypass normal
  transformation and normalization. Large finite-depth lists use four stable radix passes,
  preserving descending depth, foreground-last and address-based ties (including signed zero).
  Small lists and nonfinite depths keep the comparison sort.
  Lists record whether they contain above-HUD objects. The smooth compositor then chooses a
  whole picture before drawing, instead of rendering all the geometry in parts and rendering it
  again after discovering radar blips. HUD stencil snapshots and restores run in independent row
  bands using the existing worker pool.
  These avoid redundant work without substituting simpler models or reducing draw distance.

`make test-swa-wrap` checks rendered ship and cluster positions on every frame from the first cockpit picture
at 6072 through 6180, and from 6968 through 6972 in 16:9, with both LOD settings on the interpreter
and native backend. It requires ships and clusters before their objects exist, as well as before
model caching, and checks that the cluster handoff does not duplicate origins.
Every in-view ship or cluster above 17%
brightness must have a predecessor within 4,096 world units after removing camera rotation,
well below the 131,072-unit periodic offset. Each frame's game RAM also matches an arcade-distance
run using the same LOD setting; native runs have no interpreter fallback. The Arcade run must have
no periodic extras and no early ships or clusters. After switching the Full run to Arcade, its
rendered picture must match the Arcade-only run pixel for pixel.
The run continues through frame 29000 into the second attract demo, checking every 100 frames
that neither Full nor Arcade draws asteroid clusters in the Death Star scene and that prefetch
remains disabled there, on both backends and with both LOD settings.
Optimized copies also match the uncached, unbounded path pixel for pixel over the opening and
Z-fold transition, with additional 3x-scale snapshots. Bounds and the depth-sort ordering have
focused tests, including mixed-sign depths, signed zero, and the comparison/radix threshold.
Smooth pictures at 1x and 3x also match whole-frame drawing at three fractional moments across
seven opening and later-field snapshots, and above-HUD scenes must execute just one below-HUD
and one above-HUD pass, not render the whole scene twice.
A local Metal probe at 3x, AA off and smooth full-detail rendering, compared the previous and
optimized paths at frames 6142, 6250, 6972, 8000 and 9000. Opening/transition render times fell
from approximately 5.5–6.1 ms to 3.6–4.0 ms, and later-field times from 16.5–18.2 ms to
4.5–5.2 ms. Polygon counts and rendered pixel hashes matched at every sampled moment, and Metal
matched the CPU's pixels. These are rendering measurements, not whole-application FPS guarantees.

A session probe fitted the rotation to every drawn asteroid over 37 matrices (total error
`3e-4`). Every finished list of the attract mode's field (frames 6100–9700) has the stars. A
second probe compared each list's drawn objects, copies included, with the list before's,
turned by the stars' matrix. With Full, no Star Destroyer or asteroid appears on screen at more
than 17% brightness without being in the list before; the only objects that do are the game's
own TIE fighters, explosions and debris. No game RAM changes, and `make test-swa-recording` checks that copies of both kinds are
drawn over the whole game.

### Building, running and testing SWA

The US `swa.zip` set has a registered profile, checked ROM tables and a host that recompiles the game
to native code when it starts, as Virtua Racing's does:

```sh
make swa-regions                   # write the development regions to build/swa/
make swa                           # build build/bin/swa (native recompilation at startup)
make test-swa-profile test-swa-romset
make test-swa-boot                  # two 1800-frame cold boots; needs model1io.zip too
make test-swa-controls              # buttons and axes against the game's own input test
make test-swa-dsb                   # the Digital Sound Board, stubbed and in the attract sequence
make test-swa-gameplay              # Rebel Attack (both seats) and Training, to game over and back
make test-swa-video                 # name-entry priority and real-input destroyer crash regression
make test-swa-recording             # recorded human runs: continues, and the whole game to its ending
make swa-coverage                   # record those runs as hints for the recompile
make swa-native-lockstep            # native code against the interpreter, all scenarios, the whole game
make swa-lockstep                   # the same for the generated C++
build/bin/swa --arcade --scale 1 --aspect 4:3
```

Keep your own `swa.zip` and `model1io.zip` in `roms/`. The runtime ZIP loader and the development
loader both place the program at `0xf80000`, `0x000000` and `0x080000`, and reload the byte-swapped
sound program at `0x80000`. The TGP program, polygon/data ROMs and DSB Z80/MPEG ROMs are also loaded
and checked. These tables target MAME 0.289's US set, including `315-5711.bin` with CRC32
`6a21f304`. Loading it is not a claim of hardware-perfect geometry. Other TGP checksums and the
Japanese `swaj` program are not supported by these tables.

#### Replay to manual play

The SWA desktop host accepts a recorded cabinet-input prefix. With the current
session-generated trench recording (not shipped with the game):

```sh
build/bin/swa build/swa --replay-inputs build/swa-trench.inputs
```

It cold-boots, fast-forwards those inputs without rendering, verifies the final
battery/work-RAM checksum, and **pauses at the handoff**. Press **P** to take over
both seats with the usual keyboard or gamepad controls; no scripted steering or
firing remains active. Esc cancels during replay and opens the menu afterward.
Relaunch the command to retry the same phase; F3 is an ordinary game reset.

To keep your play, add `--record-inputs`:

```sh
build/bin/swa build/swa --replay-inputs build/swa-trench.inputs --record-inputs build/swa-manual.inputs
```

The output file holds the replayed prefix plus every live frame you play, with the
RAM checksum after your last frame. It is written each time you pause with **P**,
when you quit, and when a reset (F3 or the menu) ends the recording. Replaying
that file with `--replay-inputs` reproduces your run exactly and hands over at the
point you stopped, so a checkpoint can be extended by recording again from it.
Pause right after an interesting moment (a hit, a target, the end of the trench) to
mark it; the frame count in the header tells where you stopped. Each pause updates
the same file, so copy it to keep an earlier mark. The output name must be new:
`--record-inputs` refuses a file that is already there, so an earlier recording (or
the one being replayed) is never written over.

To rewind, add `--replay-until N`: only the recording's first N frames are replayed
before the handoff, e.g. a few seconds (60 frames each) before a fatal hit. A prefix
has no checksum of its own to verify; a new `--record-inputs` file from it gets its
own checksum and replays exactly like any other.

```sh
build/bin/swa build/swa --replay-inputs build/swa-continue-try2.inputs --replay-until 30000 --record-inputs build/swa-retry.inputs
```

One player can fly with both seats firing: **Esc → Cheats → Gunner assist: On**
(or `gunner_assist = on` in `settings.ini`). In PILOT & GUNNER mode, the default on the
start and continue mode menus while the Pilot stick is centred, the Gunner's stick and
laser then aim at the nearest moving enemy in reach. It drives only the cabinet's
inputs, which are recorded, so recordings made with it replay without it.

**Esc → Display → LOD** defaults to Off (`lod = off`): ships, scenery, the Death Star's
surface and every Star Destroyer keep their most detailed models at every distance. On
restores the arcade's simpler distant models. The game plays the same either way.
The post-game credits' scripted flypast uses a separate two-model switch at `0DDED0`;
LOD Off keeps its detailed model too, without admitting objects beyond Arcade's distance limit.

**Esc → Display → Draw distance** defaults to Full (`draw_distance = extended`): the
Death Star's surface reaches further, and in the asteroid field asteroids, clusters of
small rocks and Star Destroyers no longer pop in. Arcade draws what the cabinet does. Only the picture
changes, so replays keep the choice.
The ending's flypast also honours Full: its model-size cutoff and four explicit depth cutoffs
are removed, while its view-frustum tests remain unchanged. Arcade retains all five limits.
`make test-swa-ending` replays the complete-game recording into the credits on both CPU
backends and checks the submitted models and cutoff results with all four setting combinations.

`build/bin/swa build/swa --preview-credits` opens a credits preview. It fast-forwards the
complete-game input recording from a cold boot, verifies its RAM checksum, then restores
the current display settings (including LOD) and pauses at the ending. Press **P** to watch
the credits or **Esc** to adjust the display. Preview sessions never write saves, rankings
or settings. Packaged builds include the input recording; no ROM-derived state is bundled.

Replay mode ignores existing battery/EEPROM saves and never writes saves or
settings, including after manual play. It uses arcade mode, 4:3, 1x and whole-frame
rendering for reproduction; normal launches are unchanged. A missing, malformed,
wrong-game or checksum-divergent recording is an explicit error, not a handoff.
It cannot be combined with `M1_SCRIPT`. This is input replay, **not a save state**:
the game must still execute every preceding frame, and recordings may need
regenerating when emulation changes.

The text format starts with `M1INPUT 1 swa FRAME_COUNT RAM_HASH_HEX`, followed by
one row per machine frame: three decimal pressed-bit bytes, then eight decimal
raw ADC values (`-1` leaves a channel unchanged). It permits no memory writes.
Version 2 (`M1INPUT 2 ...`) adds one field after the hash: the 128-byte EEPROM
the cold boot starts from, in hex; version 1 starts from blank saves. A recording
made from a replay keeps its prefix's EEPROM, so old version-1 recordings replay as
before.
The current recording hands over after gameplay frame 12670, with shield 832,
just before the next constriction; replay takes about 14 seconds on the development
machine. The session-local route probe can export these prefixes, including the real
Test/Service inputs that select EASY settings. `make test-host-input-replay`
checks the format's bounds, truncation and rejection paths.

**This is not finished support yet.** Scripted games play from coins to game over (below), natively
and on the interpreter, but camera RAM identification remains to be done: that address is left
unset, and the original boot sequence is shown rather than skipped (the mode byte is `40F003`,
below). Release packaging covers VR and SWA (`tools/games/swa/release`).

SWA draws a new 3D picture every two video frames (30 a second) throughout play, like VR. It
starts at Frame rate 30 (Arcade), each picture as the game drew it; choose 60 or 120 under the
menu's Frame rate to blend between them. The blending pairs the parts by their place in the list alone (no
table of the ships or the camera yet). Its parts are taken as separate ships and shots: copies of
a model pair by the least total move, each part moves as one rigid motion, fast parts (a shot or
fighter passing the camera) are drawn as the game has them, and a shot appearing is no cut.
Much of play is still drawn unblended. Replays always run at 30 FPS.

Foreground polygons (display-list command `0x41`) are masked only by the HUD layers' bright
features, not by the background picture or the regular 3D scene. This keeps the name-entry letters
in front of the photograph while preserving cockpit/radar features. `test-model1-video` checks
this separation at 1x/2x and 4:3/16:9; `test-swa-video` also reaches the real name-entry screen
and checks that the photograph does not cut holes in the letters. It also reproduces the
falling initials at 4:3 and 16:9: above-HUD matrix slots are excluded from camera fitting and
camera-based re-pairing, so the letters blend from their actual older poses instead of poses
invented from the turning letter ring's motion. The test checks both interpolation phases,
including the falling motion, without changing the game's animation.
It also reproduces the
destroyer-stage malformed object through real cabinet controls and verifies execution continues
past the former crash. Object decoding bounds-checks texture and polygon accesses and reports
invalid requests explicitly; it does not patch ROM execution or claim second-objective completion.

#### Native recompilation

SWA runs its program from the low ROM copy (`0x0c0000`–`0x0fffff`), so the code analyser
(`src/rt/analyse.cpp`) treats `0x000000`–`0x0fffff` as code as well as Model 1's usual ranges; VR's
and VF's recompiles are unchanged by it. `assets/games/swa/swa_map.txt` is made from the scripted
runs (`make swa-coverage`) and the entries the runtime noted when native code fell back to the
interpreter (`build/cov/swa/runtime_entries.txt`). Most of those are pseudo-calls: the game pushes a
return address and branches (and its reset pushes one and runs `RETIS`), so the code returned to has
no caller in the native code and must be an entry of its own. The map was regenerated until the
lockstep noted no more. `swa-native-lockstep` and `swa-lockstep` run seven scenarios with
`--strict` (no fallback), comparing registers, RAM and rendered frames with the interpreter. Six
run to frame 38,400: the five scripted ones and `recording`, a human's recorded run, whose length
set that figure. The seventh, `complete`, is a human's recorded run of the whole game and runs to
frame 57,600, through the Death Star and the ending. Coverage replays the same seven.
`test-swa-gameplay` plays all five scenarios natively with sound. Code the scripts never reach
(other missions' branches, the test menu) may still fall back to the interpreter, which is correct
but slower, and is noted for the next map.

The shipped map also includes entries collected during manual play. These remove the recorded
fallbacks, but the console log does not record inputs, so it cannot replay or validate that manual
session. All scripted scenarios are rechecked in strict native lockstep after expanding the map.

#### Controls

The ROM's input test names the seats **Pilot** (player 1) and **Gunner** (player 2). Both seats'
buttons are on the I/O board's player 1 byte, so the host routes player 2 there rather than to the
player 2 byte; there is one Start button (the Pilot's, `0x10`), and Start 2 is never read.

| Control | Pilot (player 1) | Gunner (player 2) | Keys P1 / P2 | Pad |
|---|---|---|---|---|
| Flight stick X / Y | ADC 0 / 1 | ADC 4 / 5 | arrows / IJKL | left stick, d-pad |
| Throttle | ADC 2 | - | W faster, S slower | right stick Y (up: faster) |
| Laser | `0x01` | `0x04` | Z / U | RT |
| Torpedo | `0x02` | `0x08` | X / O | LT |
| View (VR button) | `0x10` | - | C | Y |
| Start, coin | system `0x10`, coin slots | same Start | 1 / 2, 5 / 6 | Start, LB |

Analog values are scaled to the factory calibration that the input test (page 2) reads as ±100:
sticks 27–227 centred on 127, throttle 28 (FAST) to 228 (SLOW) centred on 128. Stick X is reversed
on the hardware (low values are right), as MAME's `PORT_REVERSE`; stick Y is not, so pushing forward
dives, as on the cabinet (Game > Invert flight Y swaps that). MAME's throttle range (28–200) stops at
-72 on SLOW; the host uses the full calibrated travel. Values outside the calibration make the input
test show INVALID VALUE. The test menu's own calibration (page 2, Start) has not been exercised;
the host's ranges assume the factory values.

F2 opens the test menu: the host presses Test, then follows the
game's mode to know when the test menu is up and when it closes. SWA keeps its variables in
battery-backed RAM at R25 = `408000`, so the profile's `mode_ram` (an absolute address since then)
is `40F003` (`7003[R25]`): 1 from the Test press until EXIT, through every test, else 0. The scene
state beside it (`7009[R25]`) is no use: the test menu's list and its tests take its values 0–3,
as the attract's scenes do, so the host took entering a test for leaving the menu and restarted
the game. SWA sets no camera RAM, so its boot is not skipped and `past_boot` is always true: a
Test press during the boot opens the menu once the boot is over.
Service moves the cursor and Test selects; the stick being analog, only **9** and **F2** (or Start
for Test) do it. After EXIT, PC mode restarts the game, as VR does. The `SWA_*`
environment variables of `model1run` set raw port values.

The Game menu also has the test menu's GAME ASSIGNMENT settings, as VR's has its machine settings.
SWA keeps its settings at `7C80[R25]` (`40FC80`), 0x80 bytes: "S32A", the ROM halfword at `FF08C`,
two zero bytes, then a 0x3C-byte record and its backup copy at `+44`. The record starts with a CRC
(little-endian) and a count of saves; ADVERTISE SOUND is at `+0E` (0/1) and GAME DIFFICULTY #1–#3
(PLAYER, ENEMY, TIMER) at `+1D`–`+1F` (1–5, default 3). The CRC (`73780`) is CCITT's polynomial
from `DEBD` over the record's 0x3A bytes after the CRC, then 16 zero bits; the defaults' is `6D3A`.
At boot `736DC` loads the block from the I/O board's 93C46 EEPROM (command 3), takes the backup if
the record's CRC fails and the ROM's defaults (`73698`) if both do; leaving GAME ASSIGNMENT saves
it (`72074`: the count, the CRC, the backup, then `737BB` writes it through command 2). The host
sets a value the same way, in RAM and in the EEPROM's words (each holds two bytes, high first),
and restarts the game when the menu closes. The items show "-" until the game has loaded its
settings. On a blank EEPROM the boot's own save of the defaults does not last: the I/O board acks
command 3 before it has copied the EEPROM into the shared RAM, so its copy (about 30 ms) overwrites
part of the defaults the V60 has put there for command 2 by then. Each boot then starts from the
defaults again, which is harmless; the first save from the test menu or the Game menu makes the
EEPROM valid, and a valid EEPROM is never rewritten at boot.

Game > Play style works as VR's: PC mode is free play and Arcade mode has the cabinet's coins.
COIN ASSIGNMENT's coin/credit setting is the block's `+0F`–`+12`, one of the 26 4-byte entries
of the table at `70482` (#26, FREE PLAY, is `01 01 01 01`) or MANUAL SETTING's own values; MANUAL
SETTING's COIN TO CREDIT also sets `+13`. CREDIT TO PLAY is at `+14`/`+18` (start, PILOT/GUNNER)
and `+16`/`+1A` (continue). The game takes the setting at boot (setting it while the attract runs
still asks for coins), so `booted()` sets #26 in PC mode, keeping `+13`, and has the game boot
again; Arcade mode puts back the setting it had, kept in settings.ini as `arcade_coins` (the five
bytes in hex), or #1 after free play left by PC mode before one was kept. A coin setting changed in
the service menu in PC mode becomes Arcade mode's. SWA's boot isn't skipped (no camera RAM), so
`booted()` comes straight after the reset: with no settings saved yet it runs the game until it
has loaded its defaults (8 frames) before setting free play. The boot is about four seconds of black
before the attract either way.

The V60 interpreter and ROM-backed MB86233 reach polygon-rendered attract mode with the existing
sound board enabled, without a SWA HLE implementation. `test-swa-boot` checks two deterministic
1800-frame cold boots, FIFO word conservation and queue bounds, no empty-result reads or TGP
execution-limit hits, scanline/timer IRQ cadence, and audio pacing. With the supplied set, the
first polygons appear at frame 1106; by frame 1800 the TGP has consumed 24,559 input words and
returned 24,750 output words, with both queues drained.

#### Sound

SWA keeps the Model 1 sound board (68000, YM3438, two MultiPCMs) and adds Sega's Z80 Digital Sound
Board, which plays the music as MPEG-1 Layer II from its own ROMs (`src/machine/dsbz80.*`, after
MAME's `dsbz80.cpp`; the decoder `src/machine/mpeg_audio.*` is MAME's). As in MAME, every byte the
68000 sends on its serial link also reaches the DSB's i8251 (31.25 kbaud, one byte per 320 µs), and
the Z80 program picks out its commands; it sets start/end addresses (latched while a stream plays,
for loops and multi-part songs), volume and pan, and the stream plays at 32 kHz. Its output is
resampled into the host's 48 kHz mix at MAME's gain (1.0), under the music volume. The board is
created only when the `mpegcpu`/`mpeg` regions are loaded, so VR and VF are unchanged.

The DSB plays the Star Wars theme in the attract sequence: command `01` starts a stereo 32 kHz stream
at `0x334000` with the opening crawl's STAR WARS logo (frame 3202 from a cold boot; the logo is up
at 3204). Before that the sound board plays the Star Destroyer fly-by on its own chips, and the DSB
only receives stop commands. The DSB's samples reach the 48 kHz mix through a linear resampler kept
two source samples behind the Z80 (it delivers them at instruction boundaries); without that lead,
the last interpolation of a scanline's slice often ran past the newest sample, distorting the
music (about 20 dB signal-to-error).

`test-swa-dsb` checks the UART's pacing, receiver enable and overrun and the register latching on a
stub program, then runs the attract sequence: the theme must start with the logo, MPEG frames must
decode at 1152 samples per 32 kHz frame, and, with the other boards silent under the theme, the
mixed output must match the stream's own decode at the board's volume (over 60 dB; it measures
about 68). The stream's decode also matches ffmpeg's MP2 decoder within 2 LSB. Unverified against
hardware: the Z80 clock (MAME's 4 MHz guess), the volume register's top bit and the ports
`0xea`/`0xeb` the program also writes (ignored, as in MAME).

#### Scripted play

`src/games/swa/script.cpp` is SWA's scripted run for `model1run` (`M1_SCRIPT=1`), `model1cov` and the
tests. From a cold boot it inserts two coins during the attract's Star Destroyer fly-by (frames 1300
and 1340; SWA needs 2 credits), presses Start to open the mode menu, confirms PILOT with Start and the
Rebel Attack mission with Start, then flies with a seeded random stick and throttle, firing the
lasers in bursts and a torpedo every five seconds. The `gunner` scenario inserts a third coin
(PILOT & GUNNER needs 3 credits), pulls the stick back to pick that mode and fires the Gunner's
buttons too. From frame 3700 the Gunner's stick repeats right, left, down and up, holding each for
120 frames with the other axis centred. Channels 4/5 carry these inputs independently of the
Pilot's seeded controls on 0–2; unused channels remain unchanged.
The `training` scenario stays in PILOT mode, then pulls the stick back on frames 1510–1539 to
select Training before confirming the mission. It uses the same seeded flying and firing.
The `continue` scenario starts a solo Rebel Attack, waits for the failed mission's continue
offer, inserts one coin, presses Start for YES and confirms PILOT with Start. It reads the
reference machine's state to time those inputs; it never writes game RAM. A solo continue costs
one credit, unlike the two-credit fresh game. The resumed attempt must consume the credit,
reset the score, start a fresh 180-second clock, count down and score again. The second continue
offer receives no further coins or Start presses and expires before final game over and ranking.
With seed 12345 the first offer appears at 14506, the fresh clock at 15001, the second offer at
27045, game over at 31775 and attract at 32718.

With checks on, the original scenarios must be credited, select the expected mission (the initial clock shows
180 s for Rebel Attack, 120 s for Training), start the flight (the clock counting down), score
(and, for `gunner`, the Gunner score and all four aim directions), reach game over and return to attract. Rebel Attack must leave
the final score in the rankings. With seed 12345 its flight starts at frame 3206; the solo run reaches
game over at frame 16782 and attract at 17725. The moving-Gunner run reaches those at 19614 and
20557. Training instead must leave the rankings unchanged: this run
has no name entry, reaches game over at frame 10732 and returns to attract at 10736, after starting
the flight at 3506. The checks read battery RAM found by watching runs against the
screen, not from the program's code:

| Address | Observed meaning |
|---|---|
| `0x40f008` | sequence: 1–9 attract, 11–13 credited and playing, 14 game over and rankings |
| `0x40f009` | observed subsequence with sequence 13: 1 mode/intro, 3 opening flight, 4 next-objective briefing, 5 next stage, 12 continue offer (unset clock) |
| `0x40f0e0` | credit counter |
| `0x40f334` | time left, 16-bit, in 1/30 s (the HUD's TIME) |
| `0x40f340`, `0x40f342` | calibrated Gunner Y/X inputs, signed 16-bit |
| `0x40f410`, `0x40f510` | Pilot and Gunner scores, 32-bit BCD |
| `0x40f100` | PILOT rankings: ten 8-byte entries, BCD score and name |
| `0x40f150` | PILOT & GUNNER rankings: ten 12-byte entries, the team's total and both names |

Read-only destroyer-route tracing additionally identified the ship object through the 16-bit
pointer at `0x40f408`: its address is `0x400000 | pointer`. Offsets `+0x0c/+0x10/+0x14`
are float32 world X/Y/Z; `+0x18/+0x1a/+0x1c` are 16-bit pitch/yaw/roll angles.
The authoritative shield word is `0x40f772`. These are diagnostic observations, not cheats
or new progression checkpoints. See [the course investigation](#tracing-the-destroyer-course)
for the collision-grid trace, the experimental follower's distinct pitch/yaw control
models, and its reproducible live-shield passage beyond local Z=130000.
[Damage-source tracing and experimental target engagement](#separating-trench-damage-and-improving-target-engagement)
raise the shield word at that checkpoint from 320 to 832.
[Tracing and dodging the larger launcher volley](#avoiding-the-large-launcher-volley)
preserves that shield through local Z=135000 and extends live-shield progress to
161199 units, using a mesh-checked Pilot descent rather than suppressing the shot.
[Avoiding the next fixed expanding hazard](#avoiding-the-fixed-hazard-at-frame-12644)
extends the descent, retains shield 832 through local Z=140000, and reaches
162800 units with live shields.
[Correcting the constriction planner](#clearing-the-frame-12737-terrain-collision-and-handing-over-to-a-human)
then gives zero terrain hits through Z=150000 with shield still 832 and maximum
live-shield progress of 174637 units. Later terrain collisions remain: this probe
still does not complete the second objective and is not part of the shared scenario.

A human player has since completed the trench objective from that handoff, recorded with
`--record-inputs`. `test-swa-recording` replays the committed recording
(`tests/games/swa/recordings/manual-trench-to-continue.inputs`) on the interpreter and on native
code with sound. It requires the RAM checksums at the trench handoff (16,600 frames), next-stage
arrival (21,635), continue offer (24,755) and the continued attempt's end (38,123), and every
sequence, subsequence and shield change from the handoff on: the trench objective at frame 17,961,
next-stage flight at 22,016, two moving-collision hits and the continue offer at 24,644, then the
continue (that stage again, full shield), eight more hits and the next offer at 37,987. The same inputs
are the `recording` scenario of the coverage and lockstep tools, so the native map covers the
manually reached code with no interpreter fallback.

The test also replays a second recording,
`tests/games/swa/recordings/manual-complete-game.inputs`: a player finishing the game from
the same continue offer, using `--replay-until` rewinds and the Gunner assist (both are only
cabinet inputs in the file). It checks the RAM checksums at 16,600, 21,635 and 24,755 frames
(shared with the first recording), at the Death Star's continue offer (44,637), in its tunnel
after continuing (50,523) and at the ending (57,549). It also checks all 72 sequence,
subsequence and shield changes from the trench handoff on, including phase 3's objective at
31,872, the Death Star's tunnel at 35,902, the reactor at 54,561 and the ending at 56,742.
Both recordings must replay with no interpreter fallback; the test takes about two minutes. The
`complete` coverage scenario replays the same inputs, so the native map covers the whole game.

`test-swa-gameplay` runs the original three scenarios to frame 22,000, `continue` to 36,000
and `progression` to 10,000
with sound. In the default run it also checks
that the DSB plays the in-game music during the flight (a looping stream outside the attract theme;
it loops about every 3,340 frames) and that a silent run matches one with sound. The scripted Rebel
Attack runs end by the clock; Training ends earlier. Later stages, the trench run, successful
mission completion and team-mode continuation are not comprehensively checked. Last, it plays
all five scenarios again on native code from the shipped map, with no interpreter fallback.
The continued run must have the same final battery/work RAM hash as its interpreter run.
Negative tests withhold either the continue coin or Start: neither may resume flight or pass
the scenario. For a focused continuation check:

```sh
make build/bin/swa_gameplay_test
build/bin/swa_gameplay_test build/swa --continue
```

The gameplay test also compares five controlled runs: centred Gunner, then each axis at its two
extremes with the Pilot centred and firing released. At frame 4000 the reticle must move over
100 pixels horizontally or 70 vertically in the correct direction, without moving the other axis
or changing the picture outside the old/new reticles. The observed shifts are ±141 and ±93 pixels.
This checks independent in-game aiming, not just score or ADC delivery. To run this focused check:

```sh
make build/bin/swa_gameplay_test
build/bin/swa_gameplay_test build/swa --aim
```

The shared `progression` scenario completes the opening Rebel Attack objective.
It selects PILOT & GUNNER, holds the Pilot centred at fast throttle, fires both
lasers and pulses both torpedoes every 90 frames. Every fourth frame, a simple visual heuristic
aims the Gunner at the blue target pixel nearest the screen centre, using the measured reticle
calibration. These are ordinary inputs; no scores, enemies, timers or game states are changed.
Its controls are independent of the random seed. The Super Star Destroyer briefing appears at frame 8568, followed at 9574 by
the next stage and a 60-second bonus (raw clock 2630 to 4430). The next-stage clock must then
count down (first observed at frame 9576). These checkpoints are required by `--scenarios`,
with a minimum of 10,000 frames, instead of requiring game over or a ranking entry.
The gameplay test runs it on the interpreter with and without sound and on native code with
sound, requiring identical final battery/work RAM hashes and no native fallback. Repeated
drivers with different seeds must emit identical controls. A matching run without firing
must not reach either success transition within 10,000 frames and must fail the scenario.
Coverage and strict native/generated-C++ lockstep include `progression` for 38,400 frames,
including playback after its required objective has completed.
This verifies one successful objective, not completion of Rebel Attack. The blue-pixel aiming
heuristic can also target engine details; its success checks have been validated at 1x, 4:3.

```sh
make build/bin/swa_gameplay_test
build/bin/swa_gameplay_test build/swa --progression
# --objective remains an alias for the same focused checks.

make build/bin/model1run
mkdir -p build/swa-progression-frames
M1_SCRIPT=1 build/bin/model1run --game swa --scenario=progression \
  build/swa 10000 600 build/swa-progression-frames
```

For headless screenshots and FIFO diagnostics:

```sh
make build/bin/model1run
mkdir -p build/swa-boot
M1_TGP_TRACE=1 M1_WAV=build/swa-boot/audio.wav \
  build/bin/model1run --game swa build/swa 1800 300 build/swa-boot
```

The runner enables the sound board only when `M1_WAV` is set. The game runs the same without it
(the main CPU's bytes to the board are dropped): `test-swa-gameplay` checks that a silent run's RAM
matches one with sound after 8000 frames of play, so the silent coverage runs follow the same game. FIFO input waits are normal and resume when more data arrives. The TGP
still runs on demand, not on a cycle-accurate parallel scheduler: these checks establish a
repeatable boot and the runtime's timing, not hardware-accurate TGP latency or geometry.

### What the tests establish, and what remains

The main local checks are:

- `make test-swa-profile test-swa-romset`: profile and loader layout.
- `make test-swa-boot`: repeated interpreter boot, FIFO invariants, IRQ timing and audio pacing.
- `make test-swa-controls`: button routing and analog ranges against the game's input test.
- `make test-swa-dsb`: serial receiver, MPEG controls, real music trigger and audio comparison.
- `make test-swa-gameplay`: all five scenarios with sound, silent/sound RAM agreement, and
  native runs with no interpreter fallback; also deterministic Gunner inputs and on-screen
  independent aiming, plus continuation checks with the coin or Start withheld. An
  shared visual progression driver completes the opening objective, with a no-firing control.
- `make test-model1-video test-swa-video`: synthetic HUD priority and real name-entry rendering.
- `make test-swa-recording`: two human recordings replayed on the interpreter (arcade LOD, exact
  RAM checksums) and native code (LOD off and Draw distance Full, the same game RAM), with exact game-state transitions. The first runs through the trench objective,
  the next stage, a continue and the following offer. The second plays the whole game, through
  two continues, to the ending.
- `make swa-native-lockstep swa-lockstep`: all seven scenarios against the interpreter:
  six for 38,400 frames each, and the recorded whole game for 57,600.

These are ROM-backed local checks where applicable, not evidence that every cabinet behaviour
or every mission branch has been validated. The Gunner's buttons and axes are checked in the
input test and scripted play, and a solo failed-mission continue/restart is checked.
The opening objective and next-stage entry are now checked in all three execution backends, and a
recorded human run checks the trench objective and the following stage's start. Later
objectives, mission victories and team-mode continuation still lack comprehensive checks.
Camera RAM is still unidentified, so the boot is not skipped. Release packaging covers VR and
SWA: `tools/games/swa/release/game.sh`, with an icon drawn from scratch by
`tools/games/swa/release/make_icon.py` ("SW" in VR's chiselled low-poly letters, in yellow, over
stars and a trench), written to `assets/games/swa/icon` as `icon.png`, `SWA.icns` and `SWA.ico`.

The useful pattern was to keep three claims separate: the program runs reproducibly, native code
matches the interpreter, and the result matches the cabinet. Each needs different evidence.
An input test, a decoder comparison, a frame-level priority regression and a CPU lockstep are
complementary; none substitutes for the others.

## Where to look

- `src/rt/native.cpp`, `src/rt/analyse.cpp`: the start-up recompiler and code discovery. `assets/games/vf/vf_map.txt` is its
  map.
- `tools/recomp/` (`v60recomp`, `emit.py`): the ahead-of-time C++ recompiler (`make rec`).
- `tools/model1lock.cpp`: the lockstep checker. Start here to see what "identical" means.
- `src/machine/`: the Model 1 board (`model1*.cpp`): memory map, TGP glue, video, sky, sound, the I/O board.
- `src/host/main.cpp`, `scene_sync.h`, `gpu_compose.h`: the host, pacing, governor, scene sync and GPU compositing.
- `src/gpu/`, `src/machine/model1_gpu.cpp`: the GPU renderer (Metal, SDL_GPU and their shaders).
- `tools/model1run.cpp`, `tools/model1script.cpp`: the headless runner and the scripted test harness. `tools/model1cov.cpp` makes
  the coverage runs the map comes from.
- `src/games/swa/`, `tests/games/swa/`: SWA's profile, ROM layout, controls, scripted scenarios and
  ROM-backed checks. `assets/games/swa/swa_map.txt` is its native address map.
- `src/machine/dsbz80.*`, `src/machine/mpeg_audio.*`: SWA's extra sound board and MPEG decoder.
- `tests/model1_video_test.cpp`: shared rendering regressions, including SWA's name-entry priority.
- `git log`: each commit message explains what changed, why, and how it was checked.
