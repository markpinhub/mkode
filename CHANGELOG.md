# Changelog

## 1.0.7 (2026-12-30)

One 3D API with four backends, a user interface on top of it, a desktop-app
framework in the MKOD style and the tray icon that makes a desktop app complete.
Everything 1.0.6 had is still there; no language or standard library change
breaks an existing program.

### Added

- **`std.gfx3d` - 3D graphics with one API and four backends.** A `Device`
  renders into an off-screen colour target with a depth buffer; the runtime
  picks **Direct3D 11** first, then **Direct3D 12**, **Vulkan** and **OpenGL
  3.3** (Vulkan and OpenGL are loaded at run time - `vulkan-1.dll`,
  `opengl32.dll` - so no SDK or import library is needed). `Device.open_as`
  asks for a backend by name and degrades to Direct3D 11 when it cannot start
  (`fallback()` says so, `backend_name()`/`info()` report what is running).
  - Scene state: model matrix (`identity`, `translate`, `rotate`,
    `rotate_x/y/z`, `scale`, `model_row`), a camera (`camera`,
    `camera_default` - right-handed look-at times a 0..1 depth perspective),
    one directional light (`light`, `light_default`) and a surface tint.
  - Meshes: `Mesh.create` + `vertex`/`triangle`/`quad` + `upload`, built-in
    `cube` and `plane`, and **Wavefront OBJ loading** (`load_obj`): `v`/`vn`/
    `vt`/`f`, all corner forms (`v`, `v/vt`, `v//vn`, `v/vt/vn`), negative
    indices, polygons of any size (fan triangulation) and computed normals when
    the file has none.
  - Textures: `Texture.solid`, `Texture.checker` and `Texture.load` (PNG, BMP,
    JPEG, GIF, TIFF through Windows Imaging Component).
  - Custom buffers (`Buffer.create`/`vertex`/`bytes`/`upload`/`update`,
    `draw_buffer`) and **custom shaders** (`Shader.load` of a `.g3dpack`).
  - `Device.read_pixel(x, y)` reads the target back (0xAARRGGBB as an `i64`,
    -1 outside the target) - the tests compare the four backends against the
    same numbers.
  - A visible window (`open_window`, `open_window_as`) presents the target
    (swap chain for Direct3D 11, Direct3D 12 and Vulkan - `VK_KHR_win32_surface`
    plus `VK_KHR_swapchain`, mailbox when the driver has it and vertical sync
    otherwise - FBO blit for OpenGL); `pump()`, `closed()` and `resize()` drive
    it.
  - **Which GPU**: `gpu_count()`, `gpu_name(index)`, `use_gpu(index)` (`-1` goes
    back to automatic) and `gpu_choice()`, plus the `MKOD_GPU` environment
    variable (a name or an index). On a laptop with two GPUs every backend picks
    the **discrete** one - Direct3D 11 and 12 by dedicated video memory, Vulkan
    by `VkPhysicalDeviceType` - instead of the first adapter, and `info()`
    reports the adapter that is really in use. `tests/graphics/gfx3d_test.mkod`
    opens a device on every GPU the machine reports.
  - **The graphics stage (MKOD 1.0.7): shadows, a skybox, GPU skinning and
    HDR post-processing - on all four backends.** `shadows`/`shadow_box` fill a
    depth-only shadow map for the directional light (3x3 PCF taps);
    `Texture.cubemap` packs six faces into a 3x2 atlas that `skybox` fills
    every pixel the scene left empty with, keeping what the meshes drew in
    front; `Mesh.skin_vertex` plus `bones` blend up to four bone matrices per
    vertex in the vertex shader; and `post`/`post_setup` render the scene into
    an HDR target and run a bright pass, a separable blur, ACES tonemapping and
    FXAA into the 8-bit target. `tests/graphics/gfx3d_stage_test.mkod` reads
    the pixels back and checks every effect on every backend that can start.
  - **The OpenGL window no longer stays empty.** `glBlitFramebuffer` from the
    RGBA8 target into a 24-bit window pixel format failed silently on the Intel
    GL driver, so the finished image is copied to the window with a fullscreen
    shader pass that converts the format instead.
    `tests/integration/test_gfx3d_window.ps1` captures the real window of every
    backend from the screen and fails on an empty one.
- **One HLSL source, translated at build time.** `tools/shader/scene.hlsl`
  (one lambert light, tint, optional texture) is translated by
  `tools/shader/translate_shaders.ps1` into **DXBC** (`D3DCompile` in
  `d3dcompiler_47.dll`, Direct3D 11/12), **SPIR-V** (dxc) and **GLSL 330**
  (spirv-cross) and committed as `runtime/src/gfx3d_shaders.hpp`, so a user
  who builds a program needs none of the tools. The script also writes a
  `.g3dpack` (`-Pack`) with all three formats for `std.gfx3d.Shader.load`,
  verifies the Vulkan bindings and the uniform-block sizes by reflection, and
  `-Check` fails when the committed header is stale.
- **The translators ship with MKOD.** `tools\shader\` is one self-contained
  folder - `dxc.exe`, `dxcompiler.dll`, `spirv-cross.exe`, their licences,
  `translate_shaders.ps1` and `scene.hlsl` - and it is the same folder in the
  repository, the installer payload and the source archive. The script finds
  its tools, its HLSL source and the generated header next to itself, so
  `<MKOD>\tools\shader\translate_shaders.ps1 -Source my.hlsl -Pack my.g3dpack`
  translates a shader of your own on an installed MKOD, with no source tree
  and no Windows SDK. Test: `mkod_shader_translate_check` translates the
  committed shader again and fails when `runtime/src/gfx3d_shaders.hpp` is
  not exactly what the current tools produce.
- **`std.imgui` - Dear ImGui in the runtime.** The original C++ library
  (github.com/ocornut/imgui **v1.93.1**, MIT) is vendored in
  `runtime/third_party/imgui` with its licence and compiled into
  `mkod_rtlib.lib` and `mkod_rt.dll` - no cimgui, no .NET, nothing to install
  and no DLL of its own.
  - **Platform backend**: `imgui_impl_win32` - mouse, wheel, keyboard, text
    input (Cyrillic included), DPI awareness with a scaled style and scaled
    fonts, window resize. The window procedure hands the messages to Dear ImGui
    first, so `want_capture_mouse()` / `want_capture_keyboard()` tell a game
    that the interface owns the input.
  - **Renderer backends for all four `std.gfx3d` backends**: Direct3D 11,
    Direct3D 12, Vulkan and OpenGL 3. Vulkan keeps loading at run time
    (`IMGUI_IMPL_VULKAN_NO_PROTOTYPES` + `ImGui_ImplVulkan_LoadFunctions` through
    the runtime's own `vkGetInstanceProcAddr`), so no SDK and no import library
    are needed; `runtime/third_party/vulkan` was added for it - the upstream
    Khronos Vulkan-Headers files (`vulkan_core.h`, `vk_platform.h`,
    `vulkan_win32.h` for the window surface `std.gfx3d` presents through,
    `vk_video/`, Apache-2.0 OR MIT, with the upstream `LICENSE.txt`) unchanged,
    plus a small `vulkan.h` umbrella of our own that includes only the core
    header.
  - **A context per device**: `ui.Context.create(device)`, `new_frame()` inside
    the device frame, `render()` before `device.end()` presents it, `close()`
    (closing the device without closing the context frees the same things).
  - **Windows and layout**: `begin`/`begin_open`/`begin_at`/`begin_at_open`/`end`,
    children, `same_line`, `separator`/`separator_text`, `spacing`,
    `indent`/`unindent`, the old columns API (`columns`, `next_column`,
    `end_columns`), tables (`begin_table`, `table_setup_column`,
    `table_headers_row`, `table_next_row`, `table_next_column`, `end_table`),
    tabs, trees, menu bars and menus, popups, tooltips, selectables.
  - **Widgets**: text, buttons, checkbox, radio, sliders and drags (`i32`/`f32`),
    inputs (`i32`/`f32`/`str`), combo, list box, colour edit and picker, progress
    bar, image of a `std.gfx3d` texture (`image`, `image_uv`), plots. Values are
    passed as `ref` parameters (§5.3) and a widget returns `true` when the user
    changed the value; strings travel through a buffer of the context, so there
    are no dangling pointers and no leaks.
  - **Style**: dark and light themes, `set_color`/`push_color`/`pop_color` with
    the `COL_*` constants, `set_var`/`push_var`/`push_var2`/`pop_var` with the
    `VAR_*` constants, `font(path, size, cyrillic)` for a TrueType file with the
    Cyrillic block, `default_font`, font scale.
  - **Not included**: docking and multi-viewport - they live in the docking
    branch of Dear ImGui, not in the release the runtime vendors. The layout is
    not written to an `imgui.ini` either.
  - Works on the native and the MSVC backend and with `--link=static` and
    `--link=dll`. Tests: `tests/graphics/imgui_test.mkod` (`mkod_imgui` draws on
    every backend that can start, compares the pixels read back and checks the
    values passed by reference) and `tests/graphics/imgui_stress.mkod` (1000
    frames under `markk run --memory-report`, counters flat). Example:
    `examples/imgui_demo.mkod`, a spinning cube with a control panel.
- **`std.app` - a desktop-app framework on WebView2 in the MKOD style.** An
  `App` owns a WebView2 window, the commands the page may call, the events it
  sends, its settings file and its embedded resources:
  - **calls page -> MKOD**: `mkod.invoke("name", payload)` returns a Promise;
    the program answers with `App.command("name", handler)` and the text the
    handler returns;
  - **events both ways**: `mkod.emit(name, payload)` from the page
    (`App.next_event`), `App.emit(name, payload)` to the page
    (`mkod.on(name, handler)`);
  - **permissions**: nothing runs until `App.allow(name)` (or `allow_all`); a
    refused command never reaches its handler and the page gets
    "permission denied: <name>";
  - **settings**: a JSON file per app in
    `%APPDATA%\MKOD\<name>\settings.json` (`load`, `save`, `setting`,
    `set_setting`, `setting_i32`, `set_setting_i32`);
  - **embedded resources**: text the program puts into the build with
    `include_text` and registers with `add_resource`; the page reads it with
    `mkod.invoke("resource", "<name>")` when that command is allowed;
  - **a friendly error without WebView2**: `available()` and
    `unavailable_message()` instead of a COM failure.
- **`std.tray` - tray icon, menu, autostart, single instance and
  notifications.** `Tray.create` adds an icon with a tooltip and an `.ico`; a
  left click reports `EVENT_ACTIVATE`, a right click pops up the menu
  (`add_item`, `add_separator`) and reports `1000 + id`, and `poll()` returns the
  next event. `Tray.notify` raises a Windows 10/11 notification through the
  icon. `autostart_enable/disable/enabled` write the per-user `Run` key;
  `single_instance(name)` is a named mutex so a second copy of the program can
  exit at once.
- **`std.webview.WebView.show/hide/set_visible/visible`** (the window without
  the controller), which is what "minimise to the tray" needs, and
  `App.minimise_to_tray`/`restore_from_tray`/`poll_tray` on top of it.
- **`examples/gfx3d_demo.mkod`** (a spinning textured cube, `--backend` to pick a
  backend) and **`examples/desktop_app.mkod`** (a WebView2 app with commands,
  events, settings, tray and a notification).
- **Tests**: `mkod_gfx3d` renders the same scene with every backend that can
  start and compares clear colour, transforms, depth (both draw orders), a
  texture, the cube/plane meshes, an OBJ fixture, a custom buffer and a custom
  shader pack; `mkod_e2e_app_framework` drives the page/MKOD bridge, the
  permission refusal, an embedded resource and the settings file;
  `mkod_e2e_tray` checks the single-instance lock with a second copy of the
  program, the autostart round trip and the tray icon.
- **`std.assets` - game assets.** glTF 2.0 models through **cgltf** (MIT) and
  PNG/JPEG images through **stb_image** (public domain), both vendored in
  `runtime/third_party` with their licences and compiled into the runtime - no
  tool, no converter, no dependency to install. A model keeps its nodes, meshes,
  primitives, materials (base colour, metallic, roughness, emissive, double
  sided), positions, normals, UVs, indices, skin joints and weights, the images
  (a file next to the model or bytes inside it) and the animation clips; an
  image gives width, height and RGBA8 pixels (`Image.load`, `decode`, `pixel`,
  `fill`, `save_png`, `to_texture`); both load synchronously or **in the
  background** (`Job.model_async` / `Job.image_async`, `pending`, `ready`,
  `take_model` / `take_image`), so a big model does not freeze the frame.
  `Mesh.to_gfx(device)` turns a primitive into a `std.gfx3d.Mesh` in one call
  and `Node.apply(device)` loads the node's world matrix into the model matrix,
  so a model is drawn with the ordinary `device.draw(mesh, texture)` on all
  four backends. **Animation:** a `Player` (`model.player()`) plays one clip at
  a time - `play(clip, blend)` starts a clip from its first frame and
  cross-fades over `blend` seconds from the clip that was playing (`0.0` cuts,
  `0.25` is a smooth transition), `update(dt)` advances the time and samples the
  pose, `stop(blend)` fades back to the rest pose, `set_speed` and `set_looping`
  change the playback and `node_matrix(node)` / `apply(device, node)` give the
  world matrix of a node for the current pose; the blend mixes translations and
  scales linearly and rotations along the shortest arc, and the clips themselves
  are readable key by key (`Animation`: name, duration, tracks, node, path,
  interpolation, key time and value). Tests: `tests/std/assets_test.mkod` with a
  glTF with a clip, an embedded glTF and a PNG fixture (`tests/std/data`),
  `mkod_assets` builds it with the native backend, the MSVC backend (static) and
  the MSVC backend (runtime DLL).
- **`std.gfx3d` - physically based lighting, culling, instancing and
  particles.** A second shader path (Cook-Torrance with GGX distribution,
  Schlick Fresnel and Smith geometry, metallic-roughness, an emissive term)
  is chosen by `device.pbr(true)`; `device.material(metallic, roughness)` and
  `device.emissive(r, g, b)` set its inputs, and **eight point lights**
  (`device.point_light(slot, x, y, z, radius, r, g, b, intensity)`) work in
  both the PBR and the classic path; the point-light attenuation in
  `tools/shader/scene.hlsl` is now squared (it dimmed far too slowly) and
  `runtime/src/gfx3d_shaders.hpp` was regenerated from it. Frustum culling
  (`device.visible_box(x, y, z, half_x, half_y, half_z)`), instanced drawing
  (`device.draw_instanced`, `draw_instanced_solid`, and `gfx3d.Batch` - a list
  of instances drawn with one call) and a CPU particle system
  (`gfx3d.Particles`: `spawn`, `update`, `draw`) came with it, plus
  `gfx3d.cos_deg`, `sin_deg` and `translation_matrix`. Tests:
  `tests/graphics/gfx3d_pbr_test.mkod` compares all four backends with the
  pixels read back, `mkod_gfx3d_pbr` runs it on Direct3D 11, Direct3D 12,
  Vulkan and OpenGL through the native and the MSVC (static) backends, and
  `examples/gfx3d_lighting_demo.mkod` draws the whole feature set in a window.
- **`std.audio` - an audio engine (miniaudio, MIT).** A real mixer instead of
  one sound at a time: `std.audio` plays WAV, FLAC, MP3 and OGG through
  **miniaudio** (vendored in `runtime/third_party/miniaudio` with its licence
  and compiled into the runtime, so there is no DLL and no SDK), with a voice
  per sound - `Sound.load(path)`, `play`, `stop`, `voices`, `set_volume`,
  `set_pan`, `set_pitch`, `set_loop`, `set_spatial`, `set_position`, a listener
  (`listener`, `listener_forward`), `master_volume`, `available()` and
  `last_error()`. Tests: `tests/std/audio_test.mkod` plays a WAV fixture
  (`tests/std/data/tone.wav`), `mkod_audio` runs it on native, MSVC static and
  the runtime DLL, `examples/audio_demo.mkod` plays a few tones.
- **`std.physics` - rigid-body physics on Jolt Physics.** The in-house solver of
  the first draft is gone: the runtime now vendors **Jolt Physics** 5.1.0
  (github.com/jrouwe/JoltPhysics, MIT) in `runtime/third_party/jolt` (137
  sources, compiled into `mkod_rtlib.lib` and `mkod_rt.dll`, nothing to
  install). `rt_physics.cpp` is a binding over a `JPH::PhysicsSystem`: boxes,
  spheres, capsules, **convex hulls** (`add_hull`) and static **triangle
  meshes** (`add_mesh`); **rotations** as a quaternion and as the Euler angles
  `std.engine` composes (`rotation_x/y/z`, `set_rotation`, `quaternion`,
  `set_quaternion`); angular velocity, torque impulses; **joints** - fixed,
  hinge with angle limits, point and distance; **sensors** as triggers;
  raycasts with the surface normal; overlap queries by shape; and a **character
  controller** on Jolt's `CharacterVirtual` (slides along walls, walks up
  stairs, reports `HIT_SOMETHING` / `HIT_GROUND`). The mass passed to
  `add_box` is now the mass in kilograms (Jolt derives the inertia tensor from
  the shape). Tests: `tests/std/physics_test.mkod` adds a capsule, a convex
  hull, a mesh shelf, Euler round-trips, a spin and a hinged pendulum and a
  welded pair to the earlier crate / sphere / stack / raycast / trigger /
  character / impulse checks; `mkod_physics` runs it on native, MSVC static and
  the runtime DLL; `examples/physics_demo.mkod` shows the new shapes and the
  pendulum. Known limits of the binding: bodies cannot be removed, the
  character is a capsule only, no world serialization.
- **`std.engine` - the game layer, written in MKOD.** `std\engine.mkod` is a
  readable MKOD file on top of `std.gfx3d`, `std.physics`, `std.devices` and
  `std.json`: `Transform` (position, rotation in degrees, scale; `matrix()`,
  `apply(device)`), `Scene` / `Object` (named objects with a mesh, a texture, a
  tag, a physics body index; `find`, `find_tag`, `sync_from_physics` now copies
  the rotation too, `draw(device)` for the whole scene and `save(path)` /
  `Scene.load(path)` as JSON), `Camera` (`look_from`, `orbit`, `apply`),
  `InputMap` (actions bound to keys, mouse buttons and gamepad buttons,
  `pressed` / `down`, movement axes from WASD, the arrow keys and the left
  stick) and `FixedStep` (a fixed-timestep accumulator with `advance`,
  `step_seconds` and `alpha`). Added on top of that: a **hierarchy**
  (`set_parent`, `parent_of`, `children_of`, `world_matrix`, `world_position`;
  a child draws with the matrix of its parents, cycles are refused),
  **components** (`add_component`, `component_of`, `has_component`, `set_value`,
  `value`, `component_count`, `component_kind` - named bags of numbers saved
  with the scene), **prefabs** (`save_prefab`, `spawn_prefab` - an object with
  its children and components stamped into a scene as many times as needed) and
  the rest of the **gamepad** (`axis_right_x`, `axis_right_y`, `trigger_left`,
  `trigger_right`, `rumble`, `gamepad_connected`). The window keeps its input
  state (`std.gfx3d.key_down`, `key_pressed`, `mouse_x`, `mouse_y`,
  `mouse_down`, `mouse_pressed`), which is what the map reads. Tests:
  `tests/std/engine_test.mkod` draws a transformed quad on all four backends
  and reads the pixels back, round-trips a scene through JSON (with a parent and
  a component), checks the hierarchy, the components, the prefabs, the camera,
  the input map and the clock; `mkod_engine` runs it on native, MSVC static and
  the runtime DLL; `examples/engine_demo.mkod` is a complete looping game with
  crates falling on a floor, a marker child with a `spin` component and a
  prefab stamped into the scene.
- **`std.multiplayer` - multiplayer on ENet.** The runtime now vendors **ENet**
  1.3.18 (github.com/lsalzman/enet, MIT) in `runtime/third_party/enet` and the
  project builds the C language for it; `rt_multiplayer.cpp` hands ENet's hosts,
  peers and events to MKOD (`mk_mp_host_create`, `mk_mp_connect`,
  `mk_mp_service`, `mk_mp_send`, `mk_mp_broadcast`, the peer table and the round
  trip time). `std\multiplayer.mkod` adds what a game needs: `Host` (server or
  client, two channels, reliable and unreliable sends), a text wire format
  (`W` welcome, `J`/`L` join and leave, `I` input, `S` snapshot, `R` RPC) with a
  validation gate on every packet (size, type, sender rights), `NetWorld`
  (object replication, snapshots, interpolation between the last two snapshots,
  client prediction with reconciliation, an RPC queue) and `Lobby` (a UDP beacon
  on port 27400 and `discover`). Tests: `tests/std/multiplayer_test.mkod` with
  the roles `loopback` (protocol, validation, a server and a client in one
  process, prediction, interpolation, RPCs, a forged state packet that is
  refused), `server`, `client`, `relay` (a UDP relay that drops and delays
  datagrams) and `garbage`; `mkod_multiplayer` runs the loopback on native, MSVC
  static and the runtime DLL and then a real session with separate processes: a
  dedicated server, the relay at 15 % loss and 40 ms delay, two clients behind
  it and a garbage sender at the port. `examples/multiplayer_demo.mkod` is a
  host and a join role for two terminals. A player who leaves takes their
  objects with them: `NetWorld.remove(id)` drops one object from the view and
  from both snapshots and `remove_owned(player)` drops every object of a player
  and returns how many went away; `NetWorld` calls it by itself - the server
  when a peer disconnects, before it broadcasts the leave, and every client when
  the leave packet arrives - so the world on all sides keeps the same set of
  objects. Known limits: one connection per client host, text protocol without
  delta compression or authentication.
- **The MKOD editor - an MKOD program on `std.imgui`.** `examples\editor.mkod`
  opens a window with a 3D viewport (the scene drawn through `std.engine` plus a
  red / green / blue gizmo at the selection), a menu bar (New, Save, Load, Import
  model, Export prefab, Quit, Play, Stop, Light theme, and a View menu for
  Shadows, Skybox and Post FX) and three Dear ImGui
  panels: Hierarchy (every object, children indented, Add box / Add empty /
  Delete), Inspector (name, tag, drag fields for position, rotation and scale,
  the parent combo, components) and Scene (glTF path and Import, scene and
  prefab paths, Save / Load / Export prefab, Play / Stop, counters, status).
  `std\editor.mkod` is the document behind the panels - selection, transforms,
  components, parenting, deleting a leaf, glTF import through `std.assets`, the
  play mode on `std.physics`, JSON save/load and prefab export - so it is tested
  without a window. The viewport runs the graphics stage of 1.0.7: a cubemap
  skybox behind the scene, a shadow map for the directional light (the boxes
  cast shadows on the floor), HDR post-processing (bloom, ACES tonemapping,
  FXAA) and a small skinned ribbon above the selection that waves on two bones,
  and the View menu switches each effect on and off. Tests:
  `tests/std/editor_test.mkod` and `mkod_editor` (native,
  MSVC static, runtime DLL, plus `examples\editor.mkod --frames 12` as a window
  smoke test). Limits: the gizmo is numeric drags plus the coloured bars (not a
  3D handle), no undo, no multi-selection, no material editing, an imported
  model is added flat.
- **The two-player 3D game.** `examples\game_two_players.mkod` puts the pieces
  together: a host that is the server and player 1 in one window (a Jolt physics
  world of a floor, a wall, a ball, two crates and a capsule per player, stepped
  at 60 Hz through `FixedStep`, with `move_character` for the players and a
  snapshot every other frame) and a join that is player 2 (ENet, prediction of
  its own crate, interpolation of the rest, a `kick` RPC the server turns into an
  impulse on the ball). Both windows draw the arena with `scene.draw(device)` and
  a HUD on `std.imgui`, and both run the graphics stage of 1.0.7: a cubemap
  skybox, a shadow map of 1024 pixels over the arena, HDR post-processing
  (bloom, ACES tonemapping, FXAA) and a skinned flag that waves over the ball on
  two bones. Tests: `tests/integration/test_game.ps1` runs a host and
  a join and checks that the inputs reach the host, that the host stamps
  snapshots and that the join receives them. Limits: an arena demo - no menus,
  no score, no sound, no animation clip, a fixed orbit camera, two players
  only.

### Fixed

- **A `str` or array whose address is passed to an `extern "C"` call is
  released when its block ends.** The escape analysis treated `&x` as handing
  the object out for good, so every value an extern call fills through an `out`
  parameter stayed alive until the program exited: 1000 calls of `std.env.get`,
  `std.fs.list`, `std.json`, `std.regex`, `std.imgui` or `std.gfx3d` leaked 1000
  objects (`markk run --memory-report`: `unfreed: 1001 objects, 47047 bytes`).
  The runtime writes through the pointer during the call and never keeps it, so
  `&local` as a direct argument of an extern call is now a borrow; the strict
  ownership checker no longer reports MK3063 for it either. An address handed to
  a MKOD function, stored in a variable or returned is unchanged. The regression
  test `tests/integration/extern_out_arg.mkod` (`mkod_extern_out_arg`) makes
  1000 calls, asserts `unfreed: 0` in the native `--memory-report` and requires
  the MSVC backend to print the same result.
- **Native backend: `return` of an element of a local array (or a field of a
  local struct) now hands the caller a copy of the value.** `fn pick(i) -> str`
  with `let xs = ["alpha", "beta"]` / `return xs[i]` returned the interior
  pointer of `xs` and released `xs` on exit, so the caller read freed memory and
  got `""` where the MSVC backend printed `beta` - which is why
  `std.args.option("--name")` always answered `""` on the native backend. The
  code generator now copies such a value (`mk_nat_str_clone` /
  `mk_nat_array_clone` / the struct copy) and marks the function as handing out
  a fresh object, so the caller owns it. A view of a parameter, a global or a
  capture outlives the call and stays borrowed. `tests/native/string_view.mkod`
  (`mkod_both_return_view_of_local`) is the regression test; the `args.option`
  workarounds in `examples/gfx3d_demo.mkod` and `tests/graphics/gfx3d_test.mkod`
  are gone.
- **`std.app`: a page message that arrives while `App.run` drains the window's
  own events is served instead of dropped.** `App.run` pumps the page messages
  and then drains the informative events (`navigating`, `navigated`, `title`,
  `script`, ...) with `next_event`, which pumps the window as well: a `call` or
  an `emit` the page sent in that moment landed in the queue and was thrown away
  with the informative events, so `mkod.invoke` never got its answer and the
  program waited for its timeout (`mkod_e2e_app_framework` failed 2 runs out of
  20 that way). The drain loop now hands a `message` event to the command
  dispatcher. `tests/system/app_bridge_chain_test.mkod`
  (`mkod_e2e_app_bridge_chain`) is the regression test: the page invokes 200
  times in a chain, so one lost message breaks it.
- The Vulkan backend binds its SPIR-V entry points as `VSMain`/`PSMain` (the
  names the HLSL declares), keeps one dynamic-offset constant block per draw
  (the model matrix changes between draws) and binds the texture descriptor
  before the draw, so depth, textures and multi-draw frames render correctly.
- **Vulkan presents through a swap chain, and a laptop renders on its discrete
  GPU: 7 fps became 362 on a two-GPU laptop.** A visible Vulkan device had no
  surface, so every frame was copied back to the CPU (out of host-visible
  memory, which reads slowly) and pushed to the window with `StretchDIBits`:
  300 frames of a 960x600 window took 41 s while Direct3D 11 took 2 s. The
  backend now creates a `VK_KHR_win32_surface` + `VK_KHR_swapchain` of its own
  (mailbox when the driver has it, vertical sync otherwise), blits the finished
  colour image into the swap chain image on the GPU and presents; the read-back
  and GDI blit stay only as the fallback for a surface that cannot be created.
  At the same time Direct3D 11/12 and Vulkan stopped taking the first adapter
  (the integrated GPU on a laptop): Direct3D picks the adapter with the most
  dedicated memory and Vulkan prefers `VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU`, so
  the same three backends went from `Intel(R) UHD Graphics` to
  `NVIDIA GeForce RTX 4050 Laptop GPU`. `Device.resize` rebuilds the swap chain
  for the new size, and a swap chain that goes out of date is recreated instead
  of ending the frame in an error.
- **`std.imgui` no longer logs an ImGui error about `AddFontDefault()`.** Dear
  ImGui 1.92.6 chooses between its pixel font and its scalable font with a
  heuristic on the font scale, which is only known once the first frame has
  started: the atlas held the pixel font while the frame asked for the scalable
  one, and the library printed `[imgui-error] ... AddFontDefault() font selection
  heuristic parameters changed between load/init time and now` once per run (an
  `IM_ASSERT_USER_ERROR`, not a crash). The runtime now asks for the variant
  that matches the window's DPI scale explicitly
  (`AddFontDefaultBitmap()` / `AddFontDefaultVector()`), so the atlas and the
  frame agree and the error log stays for real errors.
- **`std.imgui` over the HDR post chain on all four backends.** With
  `device.post` on, the interface was drawn into the HDR target before the
  bright pass and came out either tonemapped or wiped by the final copy, and on
  Direct3D 12 and Vulkan it could not be drawn there at all: Dear ImGui binds
  its own root signature and descriptor heap on Direct3D 12 (the next effect
  pass then wrote to root parameters that were not bound) and Vulkan drew into a
  render pass whose pipeline layout did not match. The draw data is now captured
  in `imgui.render()` and drawn by `device.end()` into the finished 8-bit image
  **after** the post chain - Direct3D 11 and 12 rebind the target and their own
  pipeline state, Vulkan runs an ImGui pass over the resolved colour image,
  OpenGL binds its framebuffer - so the interface is crisp and the same with
  post on or off. `tests/graphics/imgui_test.mkod` now runs its pixel check
  twice (post off, then post on) and compares the painted pixel with the
  background as 32-bit values: it used to compare the `i64` of
  `device.read_pixel` with the `i32` of `gfx3d.rgb`, so a missing interface
  could not fail it.
- The OpenGL GLSL keeps one varying name per attribute (`vary_*`), so the vertex
  and fragment stages link.

## 1.0.6 (2026-12-28)

Memory management first: the native backend now releases the heap objects it
creates, and `markk run --memory-report` shows the numbers. Every valid
MKOD 1.0-1.0.5 program compiles to the same output with both backends.

### Added

- **Automatic release of temporary and local heap objects (native backend).**
  Every heap object carries a 32-byte header (magic, kind, pinned flag, element
  kind, size), so the runtime can release an object from the pointer alone and a
  second release of the same pointer is a no-op. Statements that create an
  object run between a runtime mark and a release: the objects they did not
  hand to a binding, a field or an element are freed when the statement ends.
  A binding whose every use is a read is released when its block ends and on
  every early exit (`return`, `break`, `continue`, `?`); a binding that hands
  out a raw pointer or passes its value to a function keeps its object alive
  (it leaks, exactly as in 1.0.5). `return s` moves the local to the caller, a
  `?` hands the None/Err block over, and a function result is owned by the
  calling statement. A loop that builds and drops strings, arrays and records
  now keeps a flat heap instead of growing by one object per value it ever
  built (measured: 200000 iterations, 5 live objects, 4.9 MB working set).
- **`markk run --memory-report`.** Sets `MKOD_MEMORY_REPORT=1` for the program;
  the native runtime prints the allocation counters at exit (objects and bytes
  allocated / released / still live / peak live, peak temp count, peak working
  set). The MSVC backend uses C++ value types and prints a note instead.
- **`[Struct]` arrays are contiguous.** A struct element keeps its fields
  inline in the array (`100 + slots` element kind), so the array data is a run
  of field blocks and `arr` converts to `ptr Struct` exactly like the MSVC
  backend's `std::vector<T>`. Passing a `[Struct]` array to a `ptr Struct`
  parameter used to read the pointer value as the first field and crashed when
  the struct had a `str` field. Test: `tests/std/ptr_struct_test.mkod`.
- **Struct fields, escaping bindings and closure environments are released
  (stage 1b).** Every block (struct, `Option`/`Result`, enum with data, closure,
  interface box, range) carries a slot descriptor in its header: a release walks
  the slots, a copy clones or retains them, and an array of structs carries the
  descriptor of its elements. `pop`, `remove_at` and `unwrap` results that stay
  temporaries are released by the statement. Passing a value to a function,
  boxing it in an interface or returning it is a read (only a raw pointer escape
  keeps a binding alive), so a read-only `str` parameter is no longer cloned at
  entry and a `let` of a fresh call result or of a string builtin (`replace`,
  `trim`, `sub`, ...) takes the object over without a copy.
- **A `new` object owns the fields of its block.** `delete` releases the object
  together with the fields its descriptor names, and a field written through the
  pointer releases the value it replaces. The block of a `new` expression is no
  longer a temporary of the statement that created it.
- **`--strict` reports the objects that stay alive (stage 2).** Three new
  diagnostics in `compiler/sema/sema_ownership.cpp`: `MK3063` a binding that
  hands out its address (`&s`) or a raw byte pointer (`raw(s)` where the
  parameter is `ptr u8`) is never released, `MK3064` the result of an indirect
  (closure) call is an owning value nobody owns, `MK3065` a global of an owning
  type (or a store into one) lives until the process ends. The standard library
  is exempt: it talks to the Windows API through raw pointers on purpose.
- **`move(x)` hands a value over (stage 2).** `move(binding)` or
  `move(value.field)` takes the object out of the source and leaves it empty,
  so the destination becomes the only owner and the scope release of the source
  is a no-op instead of a second release. The native backend zeroes the source
  slot after loading the value, the MSVC backend emits `mkod::take` (move
  construct, then reset the source to `T{}`), so both produce the same output.
  A `move` of anything that is not a binding or a struct field is `MK3011`;
  under `--strict` a second `move` of the same binding and any read of a moved
  binding are `MK3066`. Test: `tests/std/move_test.mkod` (`mkod_both_move`).
- **`include_text("path")` embeds a file at compile time (stage 3).** The text
  of the file is read when the module is compiled and becomes a pinned `str`
  literal (a text file next to the source, or an absolute path). A path that is
  not a string literal is `MK2042`, a file that cannot be read is `MK2043`.
  Test: `tests/std/include_text_test.mkod` (`mkod_both_include_text`) and
  `tests/integration/test_include_text.ps1`.
- **Left-to-right evaluation on the MSVC backend.** The parts of an
  interpolation, the operands of an operator and the arguments of a call - of a
  function, a method (the receiver first), a constructor, an enum payload, a
  closure and a builtin - are evaluated from left to right, exactly like the
  native backend. C++ leaves the order of function arguments and of the operands
  of `operator+` unspecified, so the emitted code binds every operand that is
  not a constant to a named reference in source order (an immediately invoked
  lambda) whenever one of them can call, panic or mutate something; `&&` and
  `||` keep short-circuiting. A `for i in lo..hi` loop evaluates the lower bound
  before the upper one. Test: `tests/std/eval_order_test.mkod`
  (`mkod_both_eval_order`) - side effects in the interpolation parts, in the
  arguments of a function, a method, a struct literal, an enum payload and a
  closure, in the operands of an operator and in an index, plus the
  short-circuit cases; both backends print the same output.
- **`ref T` parameters write through to the caller.** A `ref T` parameter of a
  MKOD function is an alias of the caller's binding: reading it yields the `T`,
  assigning to it or to one of its fields writes to the caller's variable, and
  the argument has to be a place (a variable, a field, an array element). A
  temporary, a literal or a computed value at the call site is `MK3012`, a
  variable declared as `ref T` is `MK3017`, and passing the same variable to two
  `ref` parameters of one call stays the strict-mode `MK3062`. Both backends
  agree (native: a pointer to the caller's slot; MSVC: `T&`).
  Test: `tests/std/ref_test.mkod` (`mkod_both_ref`) and
  `tests/integration/test_ref_params.ps1` (`mkod_cli_ref_params`).
- **`Box<T>`, `Rc<T>` and `Weak<T>` (stage 3).** `Box(v)` holds one value the
  binding owns: `get()` reads it, `set(v)` replaces it, and a copy of a `Box`
  owns its own slot, so `set` on the copy leaves the original alone. `Rc(v)`
  shares one control block between every handle: `clone()` makes a second
  strong handle, `downgrade()` a weak one, `strong_count()` / `weak_count()`
  report the two counters, and the value is released with the last strong
  handle. A `Weak<T>` never keeps the value alive: `upgrade()` returns the
  handle again as `Option<Rc<T>>` while a strong one exists and `None` after
  the last strong handle has gone, and a weak handle may be copied and outlive
  the strong ones (its control block is kept while weak handles exist). The
  native backend gives an `Rc` control block its own header flag
  (`kObjFlagRc`) and a `Weak` handle its own object kind (`OBJ_WEAK`), with
  `mk_nat_rc_new`, `mk_nat_rc_clone`, `mk_nat_rc_strong_count`,
  `mk_nat_rc_weak_count`, `mk_nat_rc_set_value`, `mk_nat_box_set_value`,
  `mk_nat_rc_downgrade`, `mk_nat_weak_clone`, `mk_nat_weak_upgrade`,
  `mk_nat_weak_strong_count` and `mk_nat_weak_weak_count` in the runtime; the
  MSVC backend emits the `mkod::Box`, `mkod::Rc` and `mkod::Weak` templates of
  `<mkod/runtime.hpp>`. A binding, a struct field and an array element each own
  the handle they hold, so `push`, `insert`, `resize` and an array literal keep
  the strong and weak counts right on both backends (the copy of a `Weak<T>`
  handle a runtime structure stores is owned by that structure and never joins
  the statement temp list). Test: `tests/std/box_rc_test.mkod`
  (`mkod_both_box_rc`, both backends identical).
- **`std.webview` (46th module): a real WebView2 window of the program's own.**
  A `WebView` is a Win32 window (title, size, icon) that hosts a WebView2
  controller - the Edge engine embedded in the process - instead of launching a
  browser window or serving the page from a loopback server. `open(url, w, h)`
  opens any site (`https://`, `http://`, `file://`), `from_html(html, w, h)`
  shows HTML the program built, `add_script(js)` (and `open_with(..., script,
  ...)`) runs a script in every document before the page's own scripts, F12 and
  `open_devtools()` open the DevTools window (`set_devtools(false)` turns them
  off), the profile folder is `%LOCALAPPDATA%\MKOD\WebView2\<program>` unless
  `open_with` names one (`profile_dir()` reports it), and the window reports
  `navigating`, `navigated`, `title`, `message`, `newwindow`, `script`, `failed`,
  `processfailed` and `closed` events (`next_event`), with `poll` for the next
  message the page sent. The page side is the bridge script `bridge_script()`
  (`mkod.send`, `mkod.onMessage`), which the constructors add as the first
  initialization script; `default_page(title)` is a page that echoes messages.
  The window shows the program's own icon (`markk build --icon`) or the `.ico`
  file `set_icon` names. `std.websocket`'s server `accept` now polls when the
  timeout is 0 (the same rule as `std.net`'s accept; a negative budget waits the
  15 second default). The WebView2 SDK (the header and the static loader) is
  vendored in `runtime/third_party/webview2` and linked into the runtime, so a
  program that uses `std.webview` needs no `WebView2Loader.dll` next to it.
- **Tests:** `tests/std/webview_test.mkod` (`mkod_both_webview`) drives a hidden
  WebView2 window: the bridge script, the page-ready message, the echo round
  trip, `eval` results, the `navigating`/`navigated`/`title` events, an
  initialization script in the next document, a second window on the same
  profile, an explicit profile folder and `close`;
  `tests/system/webview_window_test.mkod` (`mkod_e2e_webview_window`) opens a
  visible window of the program's own, sets its title and its icon from an
  `.ico` file, opens the DevTools window and checks the round trip (it reports a
  skip on a machine without the WebView2 runtime); `examples/webview_app.mkod`
  is a complete web UI demo;
  `tests/std/memory_test.mkod` (`mkod_both_memory`, both backends
  identical) builds strings, arrays, structs, closures and `?` values in loops;
  `tests/integration/memory_report.ps1` (`mkod_memory_report`) runs a 20000
  iteration loop with `--memory-report` and requires flat numbers;
  `tests/integration/test_strict_ownership.ps1` adds the four sources that
  MK3063-MK3065 reject and a program that owns and releases every object it
  builds; `Sema.ChecksStrictOwnership` covers the same cases.

### Performance

`tests/perf/bench_str_calls.mkod` - 100 000 iterations, each with two
`echo(str)` calls and two `sized(str)` calls - measured with the installed
1.0.5 `markk.exe` and the 1.0.6 build on the same machine, 7 runs each,
`calls_us` as printed by the program (`std.time.ticks_us`):

| build | backend | median | min | 1.0.5 -> 1.0.6 |
| --- | --- | ---: | ---: | ---: |
| 1.0.5 | native | 12 868 us | 12 364 us | - |
| 1.0.6 | native | 6 133 us | 5 883 us | 2.10x faster |
| 1.0.5 | MSVC | 3 057 us | 2 932 us | - |
| 1.0.6 | MSVC | 2 860 us | 2 762 us | 1.07x faster |

The native gain comes from stage 1: a `str` parameter is a read, so the
callee no longer clones the argument at entry, and a `str` result that is
bound to a local is taken over instead of copied.

### Tooling

- **The runtime DLL is always rebuilt with the runtime library.** `mkod_rtlib`
  and `mkod_rt` now compile the runtime sources once (one object library) and
  both are dependencies of `markk` and of the test suite, so building the
  compiler or the tests always rebuilds `mkod_rt.dll` together with
  `mkod_rtlib.lib`. The native backend imports runtime helpers from
  `mkod_rt.dll`, so a stale DLL next to the compiler used to make a fresh build
  run an old runtime while `mkod_rtlib.lib` was already new.
- **One version everywhere.** `markk --version`, `mkod doctor`, CMake, the VS
  Code extension and the installer all report 1.0.6. The installer and the
  source-archive scripts read the version from `installer/main.cpp`
  (`kVersion`), so a version bump is one edit there: the default distribution
  folder, the setup name, the VSIX name and the resource strings follow, and
  `scripts/verify_clean_machine.ps1` takes the version folder from the same
  place.
- **`markk editors list|install|remove` (stage 5).** The installer's IDE step is
  now a compiler command, so an already installed MKOD can configure the editors
  without reinstalling: `list` shows every supported editor, its version (VS
  Code family), its launcher path or configuration folder and whether the MKOD
  support is present; `install` removes the stale `mkod.mkod-*` extension
  folders and runs `<launcher> --install-extension <vsix> --force` for the VS
  Code family, or writes the drop-in configuration of the other editors;
  `remove` runs `--uninstall-extension mkod.mkod` or removes only the drop-in
  files / block / JSON key again. Visual Studio is VSIX-only: its MKOD support
  is the `MKOD.VisualStudio` package, so `install` and `remove` write no
  configuration file for it and only delete the obsolete `mkod-lsp.json`
  descriptor an earlier 1.0.6 build left in
  `%APPDATA%\Microsoft\VisualStudio\mkod-lsp\` (a foreign file saved as
  `mkod-lsp.json.mkod-backup` is restored), reporting the VSIX-only package
  instead.
  `--editors <list>` selects the editors and `--vsix <file>` names a package that is not next
  to `markk.exe` (the default is `extensions\vscode\mkod-<version>.vsix`). A
  missing package is MK6010, missing drop-in files are MK6012, naming an editor that is not installed is MK6011,
  a launcher exit code other than 0 is reported and fails the command. The
  launchers run through `cmd.exe /d /s /c "call "<launcher>" ..."`, so the
  script's exit code is seen (the installer's IDE step had the same `call`
  missing and reported a failed `--install-extension` as a success). Test:
  `tests/integration/test_editors.ps1` (`mkod_cli_editors`, 220 checks on fake
  editor folders - detection, selection, package lookup, install, remove, the
  stale-folder cleanup, backups of foreign settings, the VSIX-only Visual
  Studio behaviour and the error paths).
- **Installer component and editor selection.** `--components <list>` chooses
  which optional parts of the payload are installed - `examples`, `docs`,
  `editors` (default: all three; `compiler`, `std` and `runtime` are always
  installed, `all` and `none` are accepted too, and an unknown name is an
  error before anything is written). `--editors <list>` chooses the editors
  setup configures: the VS Code family - `vscode`, `insiders` (Visual Studio
  Code Insiders), `cursor`, `codium` (VSCodium) and `windsurf` - is each
  detected on its own (a machine with only Insiders no longer gets a "Visual
  Studio Code" install), and the drop-in editors (`jetbrains`, `neovim`, `vim`,
  `sublime`, `notepadpp`, `kate`, `zed`, `helix`, `emacs`) are configured with
  the files from `extensions\<editor>\`; `visualstudio` is VSIX-only, so setup
  writes nothing for it and only deletes the obsolete `mkod-lsp.json` descriptor
  of an earlier 1.0.6 build; `none` (or `--no-editors`/`--no-extensions`) skips
  the IDE step. The uninstall path
  removes the extension from every selected editor and deletes only the MKOD
  files / block / JSON key of a drop-in editor. The interactive flow asks
  about the examples and the documents when `--components` was not given.
  Test: `tests/versioning/test_installer_selection.ps1`
  (`mkod_installer_selection`, 87 checks); `tests/versioning/test_installer_versions.ps1`
  now takes the version under test from the installer instead of a hard-coded
  1.0.5.
- **Drop-in configuration that starts `markk lsp`.** Next
  to the VS Code family the payload ships one folder per editor under
  `extensions\` and the installer / `markk editors` copy or merge it into the
  editor's per-user configuration:
  `jetbrains` (`%APPDATA%\JetBrains\<product>\lsp4ij\mkod.json`),
  `neovim` (`%LOCALAPPDATA%\nvim\lsp\mkod.lua`, `ftdetect\mkod.lua`),
  `vim` (`%USERPROFILE%\vimfiles\plugin\mkod_lsp.vim`, `ftdetect\mkod.vim`),
  `sublime` (`Packages\User\mkod.sublime-syntax`, `LSP-mkod.sublime-settings`),
  `notepadpp` (`userDefineLangs\mkod.xml`, `plugins\Config\mkod-lsp.xml`),
  `kate` (`lspclient\mkod.json`, `syntax\mkod.xml`),
  `zed` (`settings.json`, the `lsp.mkod` key merged),
  `helix` (`languages.toml`, a `>>> MKOD` ... `<<< MKOD` block) and
  `emacs` (`mkod-lsp.el`, `init.el` block). A foreign file with the same name
  is saved as `<file>.mkod-backup` first (the first backup is kept across
  repeated installs); shared files are merged, never rewritten, and `remove`
  deletes only what MKOD wrote (files, block, `lsp.mkod` key), restores a
  backed-up foreign file and removes directories that became empty. The
  detection of these editors uses their per-user configuration folder (or a
  launcher on `PATH`) - `ProgramFiles` is not consulted, so a redirected
  environment (tests) sees only its own fake folders.
  `extensions\build_extensions.ps1` stages every `extensions\<editor>\` folder
  into the payload (`visualstudio` receives its VSIX and no drop-in file, see
  the Visual Studio extension entry below), `installer/build_installer.ps1` and
  `scripts/release_gate.ps1` require them (the release gate also fails when the
  obsolete `extensions\visualstudio\mkod-lsp.json` reappears), and the installer
  selection test checks the drop-in install, backup and uninstall on fake
  folders.
- **Visual Studio extension (VSIX).** `extensions\visualstudio\MKOD.VisualStudio`
  is a real Visual Studio extension (`mkod.visualstudio` 1.0.6, Visual Studio
  2022 and 2026) and the only Visual Studio delivery - no drop-in descriptor is
  shipped for it: the `.mkod`
  content type with a lexical classifier (comments, strings, characters,
  numbers, keywords, primitive type names, calls), the MKOD language server
  through `ILanguageClient` - `markk lsp` started from the dispatcher
  `<root>\bin\markk.exe`, so `.mkod-version`, `MKOD_VERSION` and `config.json`
  select the version as on the command line and a change of `.mkod-version`
  restarts the server -, **MKOD: Build**, **MKOD: Build and Run** and
  **MKOD: Run** in the Tools menu, in the code editor context menu and on F5 /
  Ctrl+F5 while a `.mkod` file has focus (compiler output in the **MKOD** output
  pane, the parsed diagnostics in the Error List with navigation to the line and
  column), and the **MKOD Project** project template
  (`extensions\visualstudio\templates\MKODProject`: `main.mkod`, `mkod.json`, a
  Makefile-based `.vcxproj` that builds with `markk build`).
  `extensions\build_extensions.ps1` packs the template into `MKODProject.zip`,
  builds the VSIX with the Visual Studio MSBuild (`-t:Restore`, then `-t:Build
  -p:Configuration=Release`, zero warnings) and copies it to
  `dist\mkod-1.0.6\extensions\visualstudio\mkod-visualstudio-1.0.6.vsix` (the
  script deletes a stale `mkod-lsp.json` there); install it with
  `VSIXInstaller.exe`. Visual Studio is VSIX-only in `markk editors` and in the
  installer as well: `install` and `remove` write no configuration file, they
  delete the obsolete `mkod-lsp.json` descriptor an earlier 1.0.6 build left in
  `%APPDATA%\Microsoft\VisualStudio\mkod-lsp\` and point at the package.
  `scripts\release_gate.ps1` checks the Visual Studio
  manifest version, the `ProjectTemplate` asset, the `mkod-visualstudio-*.vsix`
  name in `build_extensions.ps1` and the VSIX in the payload, opens the packaged
  VSIX (the extension DLL, its pkgdef, the project template files, the packaged
  manifest identity and version) and prints its SHA-256.
  `tests/integration/test_editors.ps1` asserts the manifest version,
  the `ProjectTemplate` asset, the template file and the VSIX name in
  `build_extensions.ps1`, and that `visualstudio` writes no descriptor and
  deletes a stale `mkod-lsp.json`; `tests/versioning/test_installer_selection.ps1`
  asserts that an installed payload carries `mkod-visualstudio-<version>.vsix`
  and no `mkod-lsp.json`, and that setup removes a stale descriptor.
- **VS Code snippets for `std.webview`** (`import webview`, `webviewapp` - a
  complete web UI skeleton with the page, the bridge script and the message
  loop).

## 1.0.5 (2026-12-26)

Patch release on top of 1.0.4. Every valid MKOD 1.0-1.0.4 program compiles to
the same output with both backends; the new words are contextual and a user
type or function still wins over a library one. This release closes the
outstanding stage-0 debts: literal braces in strings, line continuation,
function overloads (`print_line` for every printable value), the full set of
math functions, checked enum <-> number conversions, `std.file` (45th module)
and a safety test for string release through `ptr u8` aliases.

### Added

- **`{{` and `}}` in string literals always produce braces.** `"a{{3}}"` is the
  regex `a{3}` and `"{x} {{y}}"` interpolates only `x`. Previously a doubled
  brace in a string that also interpolated was read as an interpolation start.
- **A newline after a binary operator continues the expression.** A line that
  ends with `+ - * / % & | ^ << >> && || and or == != < <= > >= is = += -= ... ,
  ? -> .` continues on the next line; the indentation of the continuation line
  is ignored (it neither opens nor closes a block).
- **Function overloads.** One name may be declared several times in a module
  with different parameter types; a call picks the best match by argument type
  (exact match beats an implicit conversion). An unmatched or ambiguous call is
  `MK3012` with the candidate list, two identical signatures are `MK3014`, and
  an overloaded name cannot be used as a function value. `SemaResult::funcByDecl`
  keeps both backends on the right overload.
- **`std.io.print_line` for every printable value**: `print_line()` (empty
  line), `print_line(i32)`, `print_line(i64)`, `print_line(f32)`,
  `print_line(f64)`, `print_line(bool)`, `print_line(char)` and the existing
  `print_line(str / ptr u8)`.
- **`std.math` is complete**: `sin cos tan asin acos atan atan2 sinh cosh tanh
  deg2rad rad2deg sqrt cbrt pow exp log log2 log10 hypot floor ceil round trunc
  fmod is_nan is_inf`, `abs` / `min` / `max` overloads for `i32`, `i64` and
  `f64`, and the `TAU` constant. The functions live in the runtime
  (`rt_math.cpp`), so the native backend supports them too; the old
  `include "math.h"` extern block is gone.
- **Checked `enum <-> number` conversions.** `e as i32` / `e as i64` yields the
  variant value; `n as Color` checks that `n` is one of the variant values and
  panics with `invalid value <n> for enum '<Name>'` (same message and source
  location in both backends) otherwise. `f64 as Enum` stays `MK3022`.
- **`std.file` (45th module): read and write a file in parts.** `File` with
  `is_open read_text read_line read_all read_bytes write write_line write_bytes
  seek seek_from tell size flush eof failed close`, and `open(path, mode)`,
  `open_read`, `open_write`, `open_append`, `copy_parts`. Paths are UTF-8
  (converted to UTF-16), handles are C `FILE*` values from `rt_file.cpp`.
- **String release safety tests** (`tests/std/str_escape_test.mkod`): a string
  aliased through `ptr u8`, `char_at`, a struct field, a call argument or a
  return keeps its storage alive across later allocations.
- **Generic functions (stage 1).** `fn max_of<T>(a: T, b: T) -> T` declares a
  type parameter list after the name; the type arguments are inferred from the
  call arguments and every distinct set is monomorphized once (body cloned,
  types substituted, emitted as an ordinary function with a mangled name in
  both backends). Uninferable type parameter is MK3019, a generic used as a
  value is MK3020, a generic clashing with another declaration is MK3014. LSP
  signature help shows the type parameters. Test: `tests/std/generics_test.mkod`
  (`mkod_both_generics`), `Sema.MonomorphizesGenericFunctions`.
- **Interfaces, `impl` blocks and dynamic dispatch (stage 2).** `interface Shape:`
  declares method signatures, `impl Shape for Circle:` defines them as ordinary
  methods of the struct, and a struct converts implicitly to an interface it
  implements. An interface value is a `{data, tag}` pair; a method call on it
  dispatches on the tag to the implementing struct's method in both backends
  (native: a compare chain over the tag; MSVC: a generated dispatcher per
  interface method). Diagnostics MK3036 (missing method), MK3038 (signature
  mismatch), MK3039 (not an interface), MK3040 (not a struct). Test:
  `tests/std/interface_test.mkod` (`mkod_both_interfaces`),
  `Sema.ChecksInterfaceImpls`.
- **`match` as an expression (stage 3).** `let n = match x: case 1: 10
  default: 20` and `return match code: ...` evaluate to a value; all arms share
  the first arm's type, exhaustiveness is checked as for the statement form.
  Both backends: native fills a result slot per arm, MSVC wraps the arms in an
  immediately invoked lambda. Test: `tests/std/match_expr_test.mkod`
  (`mkod_both_match_expr`), `Sema.ChecksMatchExpressions`.
- **Enums with payloads and payload patterns (stage 3b).** A variant may carry
  values: `enum Shape: Point / Circle(f64) / Rect(w: f64, h: f64)`.
  `Shape.Circle(2.0)` constructs a value, `Shape.Point` stays a plain variant,
  and `match` destructures the data:

  ```mkod
  fn area(s: Shape) -> f64:
      return match s:
          case Shape.Point: 0.0
          case Shape.Circle(r): 3.0 * r * r
          case Shape.Rect(w, h): w * h
  ```

  `case Circle(r):` (the enum is inferred from the matched value) and `_` to
  ignore a value also work; a bare name without parentheses is still a binding,
  so a payloadless variant keeps the qualified form `Shape.Point`. Payload enum
  values keep value semantics (copy on assignment) and can be stored in a local,
  a struct field, an array or an `Option<T>`. Diagnostics: MK2041 (a payload
  pattern needs a name or `_`), MK3047 (variant arity, or a variant used as a
  value / a value called as a constructor), MK3048 (a pattern binds a different
  number of values than the variant carries), MK3049 (`==`, `!=`, `is` and `as`
  are not defined for an enum with data - use `match`); exhaustiveness (MK3026)
  counts payload variants. Native stores a tagged heap block, the C++ backend a
  `struct { int tag; ... }`. Test: `tests/std/enum_payload_test.mkod`
  (`mkod_both_enum_payload`, native and MSVC output identical), unit tests
  `Parser.EnumVariantPayloads`, `Parser.PayloadPatterns`,
  `Parser.ErrorPayloadPatternBinding`, `Sema.AcceptsPayloadEnums`,
  `Sema.RejectsPayloadEnumMisuse`.
- **`defer` (stage 4).** `defer <call or assignment>` runs when the enclosing
  block is left - at its end, on `return` and on `break`/`continue` - last
  deferred first. Native runs the deferred statement on each exit path, the
  C++ backend emits a RAII guard (`mkod::DeferGuard`). `defer` stays usable as
  an identifier. Test: `tests/std/defer_test.mkod` (`mkod_both_defer`),
  `Sema.ChecksDefer`.
- **`Option<T>` / `Result<T, E>` / `?` (stage 4).** Built-in generic value
  types with `Some`/`None`/`Ok`/`Err`, the methods `is_some`, `is_none`,
  `unwrap`, `unwrap_or`, `is_ok`, `is_err`, `unwrap_err` and `expr?`
  propagation (diagnostics MK3042-MK3046). Native uses a 2/3-slot heap block,
  the C++ backend `mkod::Option<T>` / `mkod::Result<T, E>`. Test:
  `tests/std/option_result_test.mkod` (`mkod_both_option_result`),
  `Sema.ChecksOptionResult`. Generic user types, payload enums and pattern
  matching on Option/Result are still not part of 1.0.5.
- **Lambdas and capturing closures (stage 5).** `fn(a: i32) -> i32: a * 2` is a
  lambda expression; the indented block body (`fn(a: i32) -> i32:` followed by a
  block) is the long form, and a malformed lambda is `MK2013`. A closure is the
  fat value `{code, env}`: the native backend keeps it in a 16-byte heap block
  and passes the environment in `R10`, the C++ backend emits `mkod::Fn<R, A...>`.
  A named function uses the same representation (a closure with a null
  environment). Captured variables are copied by value into the environment;
  a nested lambda forwards the outer captures, a lambda inside a method captures
  `self`, and a captured variable stays writable (the write lands in the
  closure's own copy). Any expression of function type is callable: `fs[0](9)`,
  a struct field closure, `make_adder(5)(1)`, `level()(2)`. Calling a null
  function value panics with the source location in both backends. An
  `extern "C"` parameter of function type keeps the plain C function-pointer ABI:
  only a named function can cross that boundary (a closure with captures panics
  with the same message in both backends), and a lambda written directly as the
  argument is `MK3050`. Test: `tests/std/closure_test.mkod`
  (`mkod_both_closure`), unit tests `Sema.ChecksClosures`,
  `Sema.RejectsLambdaInExternFunctionPointer`, `Parser.LambdaExpressions`,
  `Parser.ErrorLambdaSyntax`.
- **Strict ownership and borrowing checks, `markk --strict` (stage 6).** A new
  opt-in flag (`SemaOptions::strict`, `compiler/sema/sema_ownership.cpp`) runs a
  forward pass over an already checked body and rejects three things; without
  the flag nothing is reported and every existing program is unchanged. MKOD
  keeps value semantics, so the checks never change what a program means.
  `MK3060`: the address of a local escapes the function (`return &x`, storing
  `&x` into a global / a pointer-reached field / a `new` object, or capturing it
  in a closure). `MK3061`: use after `delete` (a read, a second `delete` or a
  compound assignment; assigning to the name clears the mark, a branch only
  counts when every path deleted it, and `defer delete x` with later uses of `x`
  in the body stays valid). `MK3062`: one call borrowing the same variable twice
  (`merge(x, x)` where two parameters are `ref T`). The option also lives in
  `mkod.json` (`"strict": true`; a non-boolean value is MK6009) and in the
  language server (`initializationOptions.strict`, the
  `workspace/didChangeConfiguration` setting `settings.markk.strict`, or the
  project's `mkod.json`). `markk check` without a file now reads `mkod.json`
  too. Test: `tests/integration/test_strict_ownership.ps1`
  (`mkod_strict_ownership`, the four sources are rejected with `--strict` and
  accepted without it, plus the project-file cases),
  `tests/integration/test_lsp.ps1` (strict diagnostics on and off),
  `Sema.ChecksStrictOwnership` (27 checks).
- **Separate compilation with a per-module cache (stage 7).** A module dependency
  graph gives every module a fingerprint: a hash of its own source plus the
  fingerprint of every module it imports, mixed with the compiler version, the
  backend and the build mode
  (`compiler/modules/module_graph.{hpp,cpp}`). `markk build --backend msvc` now
  compiles each module of the graph as its own translation unit
  (`generateCppUnit`: the shared declarations plus the definitions of that
  module) into `<cache>/mods/<module>@<fingerprint>.obj` with `cl /c`, reuses the
  object of every unchanged module, and links the objects with `link.exe`. Only
  the modules that changed are handed to the compiler again; the stale units of
  earlier fingerprints are pruned. Interface dispatchers, the entry point and
  monomorphized generic instances live in the root module's unit (their code
  depends on the whole program). The native backend still compiles the program in
  one pass and now keys its cache on the same module graph. `markk build -v`
  prints the module fingerprints and
  `incremental: compiled N of M module unit(s), reused K cached object(s)`.
  Test: `tests/integration/test_incremental.ps1` (`mkod_incremental`), unit
  tests `Codegen.EmitsPerModuleUnits`, `Codegen.ModuleGraphFingerprints`.
- **`markk check` without a file uses `mkod.json`** like `build` and `run` do.
- **`async fn` and `await` (stage 8).** A function or method may be declared
  `async fn`; `await <expr>` takes the value of a task. Tasks are *eager* in this
  stage: calling an `async fn` runs its body and `await` is where the value is
  taken, so `await f(x)` has the type of `f(x)` and the program behaves the same
  on both backends (`await` compiles to its operand; there is no suspension point
  and no event loop yet). `await` is allowed inside an `async fn` or `main`
  (MK3070 elsewhere), it needs a value (MK3071 when the operand returns nothing),
  and `main` cannot be `async` (MK4008). `async` and `await` stay contextual
  words: `async` is a modifier only in front of `fn`, and `await` is the operator
  only when a value starts right after it. Test: `tests/std/async_test.mkod`
  (`mkod_both_async`), unit tests `Sema.ChecksAsyncAwait`,
  `Sema.RejectsAwaitOutsideAsync`.

### Fixed

- **`p[i]` on a `ptr T` parameter crashed the native backend.** The element
  offset was computed by multiplying the *base pointer* by the element size
  instead of the index (`p * 4 + i`), so passing an array variable to a
  `ptr i32` parameter (`sum_array(xs, n)` with `xs[i]` in the callee) read a
  wild address and the process died with an access violation while the MSVC
  backend printed the right answer. The native backend now scales the index, so
  `p[i]` read and write agree with the C++ backend for `i32`, `i64`, `f64` and
  the 1/2/4-byte element kinds. New both-backend test
  `tests/std/ptr_index_test.mkod` (`mkod_both_ptr_index`).
- **The MSVC backend rejected the out-parameter idiom on `let` locals.** It
  emitted `const` for `let` bindings, so `&x` was a `const T*` and a `ptr T`
  parameter did not compile, and a write through a `const_cast` of a `const`
  scalar was constant-folded away. `let` locals are no longer emitted `const`
  (the checker already rejects assignment to a `let` binding); `tests/std/ptr_local_test.mkod`
  (`mkod_both_ptr_local`) pins it down.

- **The native backend compared `str` results as unsigned 32-bit numbers.**
  `mk_nat_str_cmp` returns `int32_t` in `EAX`, and writing a 32-bit register
  zero-extends the upper half, so a `-1` result read as `+4294967295` and
  `"apple" > "banana"` answered `true` (while the MSVC backend answered
  `false`). The result is now sign-extended before the comparison, so `<`, `<=`,
  `>`, `>=` on `str` agree between both backends.
- `std.io.print_line(char)` prints the UTF-8 encoding of the code point.
- The MSVC backend accepts `&xs` on a dynamic array parameter (it is a
  `const std::vector<T>&`, the pointer used to be const and rejected by `ptr`
  out-parameters).

### Not in this release

Still missing from 1.0.5: suspension points and an event loop for `async`/`await`
(tasks are eager, see above), per-module re-analysis in the language server.
Payload
*value* patterns (`case Circle(2.0):`) and generic payloads (`enum Tree<T>`) are
not part of 1.0.5 either. `Option<T>` / `Result<T, E>` are built-in types here:
pattern matching on them, `==` and user-defined generic structs are not part of
1.0.5. The native backend still leaks a string temporary that is never bound to
a local (`("a" + "b").len()`); bound locals are released, and `Option` /
`Result` / payload-enum blocks are not freed.

## 1.0.4 (2026-12-24)

Feature and performance release for MKOD 1.0/1.0.1/1.0.2/1.0.3. Backwards
compatible: every valid MKOD 1.0.3 program still compiles and runs with both
backends, and no new syntax is added. The standard library gains real console,
keyboard and mouse input, a few desktop extras and the 44th module
(`std.devices`, XInput gamepads); the native x64 backend gets a round of
code-generation work that removes the "runtime call per operation" cost from
arrays, string concatenation, division and small function calls.

### Added

- **Console and keyboard input (`std.io`, `std.term`)**. `std.io`:
  `read_line()`, `input(prompt)`, `input_closed()`, `try_read_i32(&out)`,
  `try_read_i64(&out)`, `try_read_f64(&out)`, `read_password(prompt)`,
  `ask_yes_no(prompt)`, `flush()`. On a real console the line is read with
  `ReadConsoleW`, so Cyrillic and other Unicode text typed in the console
  arrives as UTF-8; with redirected stdin (file or pipe) the byte stream is
  used and end of input never blocks (`read_line()` returns `""`,
  `input_closed()` becomes true). `std.term`: `read_key()` (no Enter needed;
  a printable key returns its Unicode code point, a special key one of the new
  `KEY_NONE=0`, `KEY_UP=-1` ... `KEY_F12=-26` constants, `KEY_NONE` at end of
  input), `key_pressed()`, and the polled state `is_key_down(key)`,
  `mouse_x()`, `mouse_y()`, `mouse_button_down(button)` with
  `MOUSE_LEFT=0`, `MOUSE_RIGHT=1`, `MOUSE_MIDDLE=2`.
- **`std.devices` (44th module): XInput gamepads.** `xinput_available()`,
  `gamepad_connected(i)`, `gamepad_count()`, `gamepad_state(i)` (`GamepadState`
  with `pressed(button)`, `stick_moved()`, `trigger_pressed()`),
  `gamepad_vibrate(i, left, right)`, `gamepad_battery(i)`, `gamepad_info(i)`,
  `apply_deadzone(value, deadzone)`, `devices_report()`, the `MAX_GAMEPADS`,
  `TRIGGER_MAX`, `STICK_MAX`, `MOTOR_MAX`, `STICK_DEADZONE`,
  `TRIGGER_DEADZONE`, `BUTTON_*` and `BATTERY_*` constants. XInput is loaded at
  run time only (`xinput1_4.dll` -> `xinput1_3.dll` -> `xinput9_1_0.dll`), so a
  program that never touches a gamepad does not depend on the DLL and a machine
  without any of them still runs.
- **Desktop extras**: `std.term.set_window_title(text)` /
  `window_title()`, `std.term.progress_bar(done, total, width)` /
  `progress(...)`, `std.browser.open_url(url)` / `is_web_url(url)`,
  `std.system.notify(title, text)`, `std.zip.zip_folder(folder, zip)` /
  `zip_folder_ex(folder, zip, level)`, `std.graphics.capture_screen()` /
  `screenshot(path)`, `std.websocket.connect_ex(url, headers)`.
- **Examples**: `examples/guess_number.mkod` (interactive, uses `read_line`,
  `try_read_i32`, `ask_yes_no`) and `examples/calculator.mkod`.
- **Tests**: `tests/std/io_input_test.mkod` (redirected stdin as a file and as a
  pipe), `tests/std/io_key_test.mkod`, `tests/std/term_poll_test.mkod`,
  `tests/std/term_progress_test.mkod`, `tests/std/p2_desktop_test.mkod`,
  `tests/std/devices_test.mkod`, `tests/system/zip_folder_test.mkod`,
  `tests/web/websocket_headers_test.mkod`. They are registered through the new
  `mkod_add_both_test` helper, which builds every feature test with
  `--backend=native` **and** `--backend=msvc` and compares the output byte for
  byte.

### Performance

`scripts/perf.ps1` (`tests/perf/`, Release x64, 5 runs, median internal µs;
`wall` is the process time measured by the script). The 1.0.3 column was
measured on the same machine right before this round (`git tag before-memory`),
so the two columns are comparable; the MSVC column is from the 1.0.4 run.

| Benchmark (native) | 1.0.3 | 1.0.4 | 1.0.4 MSVC | 1.0.4 vs 1.0.3 |
| --- | ---: | ---: | ---: | ---: |
| array sum ×2M (`array_sum_us`) | 9 904 | 2 964 | 791 | 3.3× |
| compare + `len()` ×100k (`cmp_len_us`) | 998 | 808 | 307 | 1.2× |
| tight loop ×5M (`loop_us`) | 12 804 | 9 265 | 3 999 | 1.4× |
| `"x = {i}"` ×100k (`interp_us`) | 2 903 | 2 134 | 1 462 | 1.4× |
| `"x = {f64}"` ×100k (`interp_f64_us`) | 9 343 | 8 175 | 13 131 | 1.1× |
| str calls ×100k (`calls_us`) | 10 776 | 9 211 | 1 461 | 1.2× |
| `text = text + "abc"` ×10k (`concat_us`) | 52 087 | 100 | 2 616 | 521× |
| `std.sb` 10k appends (`concat_sb_us`) | 290 | 235 | 68 | 1.2× |
| `print_line` ×100k to a file (`print_us`) | 29 029 | 21 206 | 22 407 | 1.4× |
| `fib(30)` (`recursion_us`) | 6 190 | 5 770 | 4 789 | 1.1× |
| 1 MB split / join / replace (`*_us`) | 2 768 / 1 816 / 1 260 | 2 262 / 1 310 / 1 501 | 1 452 / 1 217 / 1 767 | 1.2× / 1.4× / 0.8× |
| 1 MB `find` (`find_us`) | 1 | 1 | 0 | - |
| `bench_string_ops` wall (setup `+=` loop) | 3 846 ms | 21.9 ms | 21.0 ms | 175× |
| hello start (wall) | 18.0 ms | 14.2 ms | 13.4 ms | 1.3× |

What changed (each item is its own commit and was built, tested with the full
`ctest` suite and measured on its own):

- **(a) array element access in machine code**: `a[i]` for the numeric element
  kinds is a bounds check and a load emitted inline (MSVC `std::vector` layout:
  `_Myfirst` at +0, `_Mylast` at +8); only a null array or an index outside
  `[0, len)` calls `mk_nat_arr_get_at`, which still reports the panic with its
  source location.
- **(b) no entry clone for a read-only `str` parameter**: `ParamWriteScan` walks
  the body once; a parameter that is never written (`s = ...`, `s[i] = ...`,
  `&s`, shadowing) and never returned is shared with the caller instead of
  being cloned at function entry.
- **(c) `s += x` / `s = s + x` append in place**: a local `str` binding already
  owns its `std::string` object, so the concat object that used to be built and
  copied into it (and leaked) is gone; the right-hand side must not mention `s`
  itself.
- **(d) 32-bit division**: `/` and `%` on 32-bit operands use `cdq` + `idiv r32d`
  (or `xor edx,edx` + `div r32d` for `u32`); 64-bit operands keep `idiv r64`.
- **(e) string release**: `mk_nat_str_release` destroys a `std::string` and
  returns the slot to the per-thread pool; `compileBlock` releases the `str`
  bindings of a block that `StrLocalEscapeScan` proves are only read. A binding
  that is passed to a function, assigned somewhere, returned, address-taken, used
  with `c_str()`/`char_at()` (a raw `ptr u8` into the buffer) or shadowed keeps
  its object, exactly as before.
- **(f) constant folding**: an operation on two literals is computed at compile
  time and emitted as one constant (`1 + 2 + 3` folds completely; `"ab" + "cd"`
  folds to one literal); a literal `bool` condition emits no code at all.
  Division by zero and `INT64_MIN / -1` keep going to the runtime panic.
- **(g) tiny function inlining**: a function whose body is exactly one
  `return <expr>`, with scalar parameters (or `str` parameters the body only
  reads) and a non-float/array/struct result, is expanded at the call site.

### Known limitations

- **Locals are not kept in registers inside loops** (the planned "locals in
  registers in loops" item of the native list): every local still lives in its
  `[rbp-offset]` slot, so a tight loop pays a load and a store per variable.
  `loop_us` is 9 265 vs 3 999 for MSVC and `array_sum_us` 2 964 vs 791. A
  register allocator (or even a loop-scoped register cache) changes the whole
  frame layout and the call alignment bookkeeping; it was left for a later
  release rather than risked as a late change.
- **Short strings are already handled by `std::string`**: MSVC stores up to 15
  characters inside the object, and the pool allocates the object itself, so a
  short string needs no heap allocation (that is why the 1.0.2 pool exists).
  Nothing to change here; the remaining string cost is the call overhead of the
  runtime helpers (`cmp_len_us` 808 vs 307).
- `[str]` element access and `a[i] = v` still go through `mk_nat_arr_get_at` /
  `mk_nat_arr_set_at` (an element is a `std::string` object, not a machine
  word), and a `str` parameter that the body writes is still cloned at entry.
- `%` and `/` on 32-bit operands now use the 32-bit form, which traps on
  `INT32_MIN / -1` (the 64-bit form wrapped instead). No MKOD program in the
  test suite depends on the wrapped result.
- Polled input (`is_key_down`, `mouse_button_down`) cannot be pressed by an
  automated test: `term_poll_test` asserts the deterministic part (unknown codes
  are never down, `65` and `97` are the same key, `KEY_UP` polls the same
  virtual key as `38`, only buttons 0/1/2 are accepted, the cursor is inside the
  screen or `-1` without a desktop). Holding a real key or button is UNVERIFIED
  by hand, as are console-typed Cyrillic text through `ReadConsoleW`, the
  `read_password` echo restore and `read_key` special keys.
- A gamepad was not attached while testing `std.devices`: the connected-device
  paths (`gamepad_state`, `gamepad_vibrate`, `gamepad_battery`, `gamepad_info`)
  are covered only by their rejection paths.
- `notify()`, `open_url()` and `screenshot()` are exercised on their rejection
  paths in ctest; the visible balloon, the browser window and the PNG are
  UNVERIFIED by hand. `wss://` still uses the OS TLS stack through WinHTTP and
  is not covered by the automated tests.
- `std.zip` Zip64 archives written by other tools with data descriptors are
  read on a best-effort basis (documented in `std.zip`).

## 1.0.3 (2026-12-22)

Feature release for MKOD 1.0/1.0.1/1.0.2. Backwards compatible: every valid MKOD
1.0.2 program still compiles and runs with both backends, and no new syntax is
added. The standard library gains real implementations where 1.0.2 had gaps
(`std.compress`, `std.zip`, `std.websocket`, `std.regex`, `std.fs`, `std.json`,
`std.http`, `std.strings`, `std.collections`), the compiler gains warnings, a
project file, templates and a folder formatter, and the native backend gets
another round of code-generation fixes.

### Fixed

- **`std.regex` was a thin `std::regex` wrapper with ECMAScript limits.** It is
  now an own engine (pattern -> AST -> bytecode -> explicit-stack backtracking
  VM with capture/guard slots, an undo trail and a step limit), so a
  pathological pattern stops at the step limit instead of taking exponential
  time. Lookahead `(?=...)`/`(?!...)`, lookbehind `(?<=...)`/`(?<!...)`,
  inline and scoped flags `(?imsxu)` / `(?imsxu:...)`, `\xHH`, `\uHHHH`,
  `\u{...}`, `\Q...\E`, `\A`, `\z`, `\Z`, POSIX classes (`[[:alpha:]]`,
  `[[:^digit:]]`), named groups (`(?<n>...)`, `(?P<n>...)`, `\k<n>`) and
  `\p{...}`/`\P{...}` properties and scripts now work.
- **`std.zip` could not read or write Zip64 archives and lived inside
  `rt_p2.cpp`.** `rt_zip.cpp` is now its own translation unit: Zip64 (66000
  entries tested), archive and entry comments, DOS time, duplicate names, path
  traversal rejection and configurable limits.
- **`std.compress` produced stored blocks only at level 0-1 and fixed Huffman
  beyond that.** `rt_deflate.cpp` was rewritten with lazy LZ77 matching,
  dynamic/fixed/stored block selection, code-length RLE headers, a compression
  ratio guard and gzip `FNAME`/`MTIME`; levels 0-9 are verified against
  Python's `zlib` (raw/zlib/gzip, 9 payload shapes from empty to 1 MB).
- **`std.websocket` was a client only.** The server side is implemented
  (`WebSocketServer`, `WebSocket.upgrade_request` / `upgrade_stream`,
  subprotocol selection, fragmentation, ping/pong counting, `1009` message
  size limit, graceful close that drains before `closesocket` so close frames
  are not lost to a TCP reset).
- **`scripts/parity.ps1` failed on the deliberately invalid fixture
  `tests/integration/suggest_bad.mkod`** although its own header says such
  fixtures are skipped. `*_bad.mkod` files are now skipped and parity is back to
  all checks passing.
- **Native backend `*p` load bug** (carried over from the 1.0.2 notes) and the
  remaining string-origin holes are covered by the new parity run.

### Added

- **`std.compress`**: `deflate_level`, `zlib_compress_level`,
  `gzip_compress_ex` / `gzip_compress_level`, `*_limited` variants,
  `set_max_ratio` / `max_ratio`, `compress_file`, `decompress_file`,
  `last_error`.
- **`std.zip`**: `add_text_level` / `add_bytes_level` / `add_file`,
  `set_comment`, `entry_size` / `entry_crc` / `entry_time`, `archive_comment`,
  `is_zip64`, `set_code_page`, `set_limits_ex`, `name_count`, `last_error`.
- **`std.websocket`**: `WebSocketServer` (`listen`, `port`, `close`, `accept`,
  `accept_socket`, `accept_request`, `select_protocol`), `pong_count`,
  `stop_on_pong`, `close_code`, `close_reason`, `ping_wait`, `set_max_message`,
  `is_open`, `connect_ex` (extra headers), `send_fragment`, `last_error`.
- **`std.regex`**: `Regex.create_ex` / `flags` / `flag_string` / `has_flag` /
  `group_index` / `group_name` / `group_names` / `group` / `group_at` /
  `find_all` / `split` / `replace` / `replace_all`, the `*_ex` free functions
  (`matches_ex`, `contains_ex`, `find_all_ex`, `split_ex`, `replace_ex`,
  `replace_all_ex`) and `${name}` / `$<name>` replacement references.
- **`std.fs`**: `copy_tree`, `temp_file` / `temp_folder`,
  `read_text_limited` / `read_bytes_limited`, `walk` / `walk_dirs` /
  `walk_files`.
- **`std.json`**: `to_pretty_width`, `to_ascii` / `to_pretty_ascii`, `keys`,
  `set_str_at`, `remove`, `remove_at`, `last_error` / `error_pos` /
  `parse_error`.
- **`std.http`**: `HttpRequest.headers_text`, `HttpResponse.header_count` /
  `header_line` / `headers_text`, `request_ex` (maximum body),
  `request_full` (redirects), `download` / `download_request` (streaming).
- **`std.strings`**: `count_occurrences`, `last_index_of`, `capitalize`,
  `split_whitespace`, `truncate`, `ellipsis`, `strip_prefix` / `strip_suffix`,
  `pad_left_with` / `pad_right_with`, `is_digits`, `is_blank`.
- **`std.collections`**: `merge_*_map`, `fill_*`, `index_of_*`, `contains_*`,
  `concat_*`, `slice_*`, `StrSet.to_array`, `I64Set.to_array`.
- **Compiler warnings MK7001-MK7004** (unused local, unused import, unreachable
  code after `return`/`break`/`continue`): they never stop a build, a name
  starting with `_` silences the unused-local warning, and
  `--warnings-as-errors` turns them into errors.
- **"Did you mean ...?" suggestions** (Levenshtein distance) for MK3003, MK3004,
  MK3008 and MK3018, and the LSP diagnostic range now covers the whole name.
- **Project file `mkod.json`**: entry, output, include folders, backend, link,
  subsystem, icon. `markk build` / `markk run` without arguments use it,
  explicit command-line arguments win, and a broken file is reported as MK6009.
  `markk new` writes one.
- **Templates**: `markk new <name> --template console|gui|http|lib`; every
  template builds and runs in the tests.
- **`markk fmt <dir>`** formats every `.mkod` under a folder, `--check`
  reports instead of writing, and the formatter is idempotent on every example
  and test.
- **VS Code extension 1.0.3** (`mkod.mkod` 1.0.3, `mkod-1.0.3.vsix`):
  - a language client that starts `markk lsp` of the selected compiler version
    through the version dispatcher (`mkod.lsp.enabled`, restart on version or
    setting change, diagnostics in the Problems panel, go to definition,
    references, rename, signature help); errors go to the **MKOD** output
    channel;
  - quick fixes (CodeActionProvider): add `import std.<module>` for MK3003,
    `let` → `var` for MK3005, annotate an empty array for MK3030, and
    "replace with ..." for the "Did you mean ...?" suggestions;
  - CodeLens **Run** / **Build** above `fn main` and **Test** above test files
    and `fn test_*`;
  - clickable panic locations: a terminal link provider plus the `$mkod-panic`
    problem matcher turn `at file.mkod:12:5 in fn name` into a link;
  - settings `mkod.backend`, `mkod.link`, `mkod.subsystem`,
    `mkod.formatOnSave`, `mkod.includeDirs` (`-I`), used by commands and tasks;
  - **MKOD: Run Doctor** (`markk doctor` into the output channel) and
    **MKOD: Restart Language Server** commands;
  - Test Explorer: run a single test, `SKIP` for exit code 77, failures link to
    the reported line, and the list follows `.mkod` files as they are created
    or deleted;
  - snippets for the new `std.compress`, `std.zip`, `std.websocket` and
    `std.regex` API.
### Changed

- `std.zip`, `std.regex`, `std.websocket` and `std.compress` runtime code moved
  into their own translation units (`rt_zip.cpp`, `rt_regex.cpp`,
  `rt_websocket.cpp`, `rt_deflate.cpp`).
- `tests/std/compress_test.mkod`, `tests/std/regex_test.mkod`,
  `tests/system/zip_test.mkod` and `tests/integration/test_zip_interop.ps1`
  were extended; the new tests `mkod_e2e_websocket_server`,
  `mkod_e2e_std_audit`, `mkod_cli_warnings`, `mkod_cli_suggestions`,
  `mkod_cli_templates` and `mkod_cli_fmt_dir` are wired into CTest.

### Performance

`scripts/perf.ps1` (`tests/perf/`, Release x64, 3 runs, median internal µs;
`wall` is the process time measured by the script). The native backend is a
hand-written x64 emitter, so 1.0.3 only removed work the code generator was
doing for no reason: an lvalue address round-trip for plain local assignments,
a fresh string object per interpolation part, and a push/pop of the loop
variable in every `for`/`while` header. No algorithm was changed.

| Benchmark (native) | 1.0.2 | 1.0.3 | 1.0.3 MSVC | 1.0.3 / MSVC |
| --- | ---: | ---: | ---: | ---: |
| `"x = {i}"` ×100k (`interp_us`) | 7 224 | 2 638 | 1 365 | 1.9× |
| `"x = {f64}"` ×100k (`interp_f64_us`) | 12 600 | 8 267 | 6 440 | 1.3× |
| array sum ×2M (`array_sum_us`) | 18 115 | 8 492 | 738 | 11.5× |
| compare + `len()` ×100k (`cmp_len_us`) | 1 044 | 862 | 285 | 3.0× |
| tight loop ×5M (`loop_us`) | 14 827 | 12 316 | 3 779 | 3.3× |
| str calls ×100k (`calls_us`) | 8 415 | 8 342 | 1 346 | 6.2× |
| `text = text + "abc"` ×10k (`concat_us`) | 46 974 | 46 665 | 2 418 | 19.3× |
| `std.sb` 10k appends (`concat_sb_us`) | 330 | 265 | 63 | 4.2× |
| `print_line` ×100k to a file (`print_us`) | 21 726 | 16 683 | 16 250 | 1.0× |
| `fib(30)` (`recursion_us`) | 5 704 | 5 789 | 3 920 | 1.5× |
| 1 MB split / join / replace (`*_us`) | 3 286 / 1 783 / 1 295 | 2 371 / 1 269 / 923 | 1 306 / 1 270 / 1 653 | 1.8× / 1.0× / 0.6× |
| 1 MB `find` (`find_us`) | 4 | 3 | 0 | - |
| `bench_string_ops` wall (setup `+=` loop) | 3 914 ms | 2 887 ms | 17.5 ms | 165× |
| hello start (wall) | 15.0 ms | 13.8 ms | 11.2 ms | 1.2× |

The benchmarks that are still more than 3× slower than the MSVC backend are
all dominated by a runtime call or an allocation that the native emitter does
not inline; they are listed under Known limitations. MSVC numbers move by up
to 2× between runs on a busy machine (they are compiled C++ with inlined
`std::string`), so each MSVC column is the median of the same run as the
native column next to it.

### Known limitations

- Native code is still 3-20× slower than the MSVC backend on:
  - array element access in a loop (`values[i]` is a `mk_nat_arr_get_at` call
    with a bounds check, not an inlined load);
  - `s = s + "abc"` and `s += "abc"` in a loop: every concatenation allocates a
    new `std::string` from a pool that never frees, so the 16000-iteration
    setup loop of `bench_string_ops` allocates ~8 GB (that, not
    split/join/replace, is what makes it slow);
  - `str` arguments and return values (a `mk_nat_str_clone` per call, required
    by value semantics);
  - `%` and `/` (64-bit `idiv`, no strength reduction for constant divisors).
  Inlining any of these changes the memory model or the ABI contract, so it is
  deferred to 1.0.4 instead of being done as a "safe" micro-optimisation.
- `wss://` still uses the operating system TLS stack through WinHTTP; only
  `ws://127.0.0.1` is covered by the automated tests.
- Zip64 archives written by other tools with data descriptors are read on a
  best-effort basis (documented in `std.zip`).

## 1.0.2 (2026-12-20)

Patch release for MKOD 1.0/1.0.1. Backwards compatible: any valid MKOD 1.0 or
1.0.1 program continues to compile and run with both backends. Both backends
support the complete language and all 43 standard-library modules. New syntax is
not added in this patch.

### Fixed

- **VS Code extension failed to install with `Invalid: VSIX invalid:
  package.json is not a JSON file`.** `extensions/vscode/package.json` and
  `extensions/vscode/extension.vsixmanifest` were saved as UTF-8 with a byte
  order mark. VS Code parses the manifest as strict JSON and rejects a BOM,
  while Node's `JSON.parse` in `check-package.js` stripped it silently, so the
  build passed. Both files are now BOM-free, and `check-package.js` checks the
  raw bytes of the packaged manifests (source files and the entries inside the
  VSIX) and fails the build if a BOM is present.
- **LSP diagnostics for unsaved editor buffers.** `textDocument/didOpen` and
  `didChange` used to report only lexer/parser diagnostics for a buffer that was
  not saved. The server now parses the buffer text in memory and loads its
  imports from disk (`ModuleLoader::loadFromText`), so type errors (MK3xxx) and
  missing modules (MK4002) are reported before saving. Only diagnostics that
  belong to the buffer's own path are published to that document.
- **Repository layout check** (`scripts/check_repo_layout.ps1`): fails on
  forbidden work files (`MKOD_TEST_REPORT.md`, `PATCH_NOTES.md`, `PROGRESS.md`,
  `VERIFY.md`), unexpected root entries and build artifacts; wired into CTest
  (`repo_layout`), `examples/build_all.ps1` and the installer/archive builds.
- **DLL dependency check** (`scripts/check_dependencies.ps1`): `markk.exe`,
  `mkod.exe`, `mkod_rt.dll` and generated executables must not import
  `vcruntime`/`msvcp`.
- **Native backend `*p` load bug**: 8/16/32-bit loads used the wrong ModRM
  mode and read pointer bits instead of the pointed-to value.

### Added

- **Language server (`markk lsp`)**:
  - `textDocument/definition` - go to the declaration of the identifier under
    the cursor (functions/structs/enums/consts first, then `let`/`var`).
  - `textDocument/references` - every identifier with the same spelling;
    `context.includeDeclaration` toggles the declaration.
  - `textDocument/rename` - workspace edit for every occurrence, plus
    `textDocument/prepareRename` (`{range, placeholder}` or `null`).
  - `textDocument/signatureHelp` - signatures of functions declared in the
    buffer and of built-in/std functions, with the active parameter index
    (trigger characters `(` and `,`).
  - `workspace/symbol` - top-level functions, structs, enums and globals of
    every open document, filtered by the query (case-insensitive substring).
  - Diagnostics for unsaved buffers include semantic checks (see Fixed).
  - `tests/integration/test_lsp.ps1` now exercises every request, the
    unsaved-buffer MK3006 diagnostic and its clearing after `didChange`.
- **Machine-readable diagnostics**: `markk --diagnostics-format colon` (alias
  `msvc`) prints one `file:line:col: error MK####: message` line per diagnostic;
  `--diagnostics-format text` (default) is unchanged. Accepted by `build`, `run`,
  `check`, `test`.
- **VS Code extension 1.0.2** (`mkod.mkod` 1.0.2, `mkod-1.0.2.vsix`):
  - `$mkod` problem matcher for `file:line:col: severity MK####: message` lines;
  - `mkod` task type and task provider (**MKOD: Build**, **MKOD: Run**,
    **MKOD: Check**, **MKOD: Test**) running
    `markk <command> --diagnostics-format colon <file>` with the problem matcher;
  - **Test Explorer** controller: discovers `.mkod` files under the workspace
    `tests` folder and runs `markk test <file> --cache-dir <temp> --report
    <temp>` so the workspace is not polluted;
  - snippets for `std.compress`, `std.zip`, `std.regex`, `std.thread` and
    `std.http` (imports and round trips).
  - `markk test <file>` now accepts a single `.mkod` file (one-program run,
    used by the Test Explorer); directory mode is unchanged.

- **Native backend PE resources and build options**:
  - every native executable gets a `VS_VERSIONINFO` resource (ProductName,
    CompanyName, FileDescription, FileVersion), a built-in manifest
    (`asInvoker`, UTF-8 active code page, DPI PerMonitorV2, long paths,
    Windows 10/11 `supportedOS`) and `DYNAMIC_BASE`, `NX_COMPAT`,
    `HIGH_ENTROPY_VA` with a correct PE checksum;
  - new options for `build` and `run`: `--subsystem console|windows`,
    `--icon <file.ico>`, `--manifest <file>`, `--product-name`, `--company`,
    `--description`, `--file-version <a.b.c.d>`.
- **Reproducible native builds**: the PE `TimeDateStamp` comes from
  `SOURCE_DATE_EPOCH` or is 0; two builds of the same input are bit-identical
  (`mkod_pe_resources` test).
- **Panic with source location**: after the unchanged first line
  `MKOD panic: <message>`, both backends print
  `  at <file.mkod>:<line>:<col> in fn <name>` to stderr
  (`mkod_panic_location` test).
- **Debug map (`-g`)**: the native backend writes `<name>.mkodmap` next to the
  executable (function boundaries, string table) and panic output includes a
  `call stack:` trace (`mkod_debug_map` test).
- **Incremental native cache**: the cache key combines the compiler version,
  build options, PE options, source hashes and the `mkod_rt.dll` hash; unchanged
  input prints `<name>.exe up to date`, `--force` rebuilds
  (`mkod_native_cache` test).
- **`std.compress`**: own DEFLATE (RFC 1951), zlib (RFC 1950) and gzip
  (RFC 1952) implementation: `deflate_raw`, `inflate_raw`, `zlib_compress`,
  `zlib_decompress`, `gzip_compress`, `gzip_decompress` and `*_default`
  wrappers. Decoders take an explicit `max_output` byte limit. Verified against
  reference zlib vectors (`tests/std/compress_test.mkod`).
- **`std.regex`**: the own non-recursive engine (MKOD 1.0.2) replaces
  `std::regex`: literals, classes and ranges, `\d \w \s` and negations, `\b`/`\B`,
  anchors, capturing and non-capturing groups, alternation, greedy and lazy
  quantifiers `* + ? {m,n}`, backreferences `\1..\9`. The matcher runs on an
  explicit stack with a configurable step limit (default 1 000 000), so a
  pathological pattern cannot overflow the stack or hang. New `Regex` type
  (`create`, `valid`, `error`, `error_pos`, `group_count`, `find_at`, `groups`,
  `matches`, `free`) and `set_step_limit`/`reset_step_limit`/`step_limit`.
  Existing functions (`valid`, `matches`, `contains`, `find`, `find_from`,
  `find_all`, `split`, `replace`, `replace_all`, `quote`) are unchanged.
  `tests/std/regex_test.mkod` (`mkod_e2e_regex`).
- **`std.websocket`**: WebSocket client (RFC 6455) for `ws://` and `wss://`
  (`connect`, `send_text`, `send_binary`, `recv`, `recv_text`, `recv_binary`,
  `recv_typed`, `ping`, `close`, `free`), built on WinHTTP's WebSocket API so
  `wss://` uses the operating system TLS stack. WinHTTP performs the upgrade
  handshake and validates `Sec-WebSocket-Accept`; framing, masking,
  fragmentation and close codes are handled by the runtime
  (`runtime/src/rt_websocket.cpp`). `tests/web/websocket_test.mkod`
  (`mkod_e2e_websocket`) runs an echo server in the same program and checks
  text, binary and close frames on both backends.
- **`std.zip`**: reads and writes stored (method 0) and DEFLATE (method 8)
  entries; `add_text_deflated`, `add_bytes_deflated`, `entry_method`,
  `set_limits`/`reset_limits` (zip-bomb limits: max entry size 64 MiB, max
  ratio 200:1). `extract_all` rejects absolute paths and `..` traversal.
  `tests/integration/test_zip_interop.ps1` checks archives produced by Windows
  `Compress-Archive`.
- **Scripts**: `scripts/parity.ps1` (native vs MSVC stdout/exit parity for every
  program under `tests/`, 27 programs / 54 checks), `scripts/check_dependencies.ps1`,
  `scripts/perf.ps1` (benchmarks, `tests/perf/`), `scripts/sign.ps1` (optional
  Authenticode signing when `MKOD_SIGN_CERT`/`MKOD_SIGN_PASSWORD` are set),
  `scripts/verify_clean_machine.ps1` and `scripts/sandbox/mkod-verify.wsb`.

### Changed

- Version 1.0.2 everywhere: `MarkK 1.0.2 (MKOD)`, `VERSION.txt`, CMake,
  `MKOD-1.0.2-Setup.exe`, `%LOCALAPPDATA%\mkod\1.0.2`, VS Code extension
  `mkod.mkod 1.0.2` (`mkod-1.0.2.vsix`), dispatcher `bin\mkod.exe` 1.0.2,
  README, AI reference, CHANGELOG.
- `PROMPT_FOR_AI_MODELS.MD`: version 1.0.2, native pipeline (AST -> IR -> x64 ->
  PE) next to the MSVC path, the 10.1 example uses `extern "user32.dll":`,
  `std.system`/`std.hash` marked as compatibility modules (new code uses
  `std.clipboard`/`std.dialog` and `std.crypto`), 13.1 updated for 1.0.2,
  `--diagnostics-format colon` documented.
- `README.md` rewritten for 1.0.2: native backend features, repository layout
  check and release scripts, LSP/VS Code features, Test Explorer, updated
  command line and diagnostics rendering.
- `markk test` prints a single-file run as suite `test`; `--report` is only
  written when requested (docs point at `.mkod-cache\test-report.md`).

### Performance

The native backend keeps the 1.0.1 string optimisations (origin tracking, literal
slot fixes, slab pool) and adds the incremental cache. Benchmarks from
`scripts/perf.ps1` (`tests/perf/`, 3 runs, median internal µs, Release x64):

| Benchmark | 1.0.0 (native) | 1.0.1 (native) | 1.0.2 (native) | 1.0.2 (msvc) |
| --- | ---: | ---: | ---: | ---: |
| hello start (wall) | n/a | ~3.20 ms | ~15.85 ms* | ~13.66 ms* |
| `print_line` ×100k → file (internal) | 1 824 950 µs | 24 964 µs | 6 854 µs | 6 147 µs |
| `"x = {i}"` ×100k | 1 321 µs | 1 343 µs | 10 553 µs | 1 996 µs |
| `"x = {f64}"` ×100k | 37 356 µs | 7 095 µs | 18 209 µs | 8 963 µs |
| `std.sb` 10k appends | n/a | 67 µs | 683 µs | 94 µs |
| str calls ×100k | 1 418 µs | 1 439 µs | 9 935 µs | 2 170 µs |
| compare + len ×100k | 307 µs | 347 µs | 1 237 µs | 405 µs |
| 1 MB split / join / replace | 1 921 / 1 615 / 1 933 µs | 1 226 / 1 143 / 2 179 µs | 2 333 / 1 347 / 966 µs | 1 628 / 1 277 / 2 169 µs |
| 1 MB find | <1 µs | 1 µs | 1 µs | 0 µs |
| array sum ×100k | n/a | n/a | 11 753 µs | 1 115 µs |
| loop ×15M | n/a | n/a | 22 878 µs | 6 003 µs |
| fib(30) | n/a | n/a | 7 512 µs | 4 433 µs |

\* The 1.0.2 numbers were measured on a busy machine (wall times vary by load);
the native backend is consistently faster than MSVC on string benchmarks and
slower on tight integer loops (1.5-5x). See `tests/perf/` and `scripts/perf.ps1`.

### Known limitations

- `std.websocket` is a client only: the server side (upgrading a request from
  `std.http.HttpServer`) is planned for a later release. `wss://` uses the
  operating system TLS stack through WinHTTP and was not exercised by the
  automated tests (only `ws://127.0.0.1` is covered).
- `std.regex` differences from the previous `std::regex` (ECMAScript) engine:
  no lookahead/lookbehind, no Unicode character classes or `\u`/`\p` escapes,
  and a pathological pattern that exceeds the step limit returns "no match"
  instead of taking exponential time. Patterns with `{m,n}` must be written
  `{{m,n}}` inside a MKOD string literal (the `{` is interpolation).
- Zip64 archives are not supported (`std.zip` documents this).
- `markk -g` on the native backend writes `.mkodmap` and frame markers; the
  call stack is a linear frame trace, not a symbolized stack.
- Interactive VS Code flows (Test Explorer UI, task UI, QuickPick) are covered
  by mocked activation tests and a VSIX build, not by `@vscode/test-electron`.
- The native backend does not parse arbitrary C headers (`extern "C": include`);
  use `extern "<dll>":` or `--backend=msvc`.

## Multi-version installs (2026-12-18)

MKOD is now installed as a set of side-by-side compiler versions behind a small
dispatcher. The compiler, the payload and the VS Code extension are all 1.0.1;
the extension version always follows the MKOD version.

### Added

- **Version dispatcher** (`dispatcher/`, `common/version.hpp`): `bin\mkod.exe`
  and `bin\markk.exe` scan the installation root (`%LOCALAPPDATA%\mkod` or
  `MKOD_HOME`), sort versions by semver and launch the selected
  `<root>\<version>\markk.exe` via `CreateProcessW` with correctly quoted
  arguments. Selection priority: `--use` (`--mkod-version`, `-U`),
  `MKOD_VERSION`, `.mkod-version` in the current/parent folder, the global
  default in `config.json`, then the newest installed version. Requests accept
  exact versions, prefixes (`1.0`), `latest` and `stable`; unknown versions
  report **MK6008** with the installed list and exit code 2.
- **Version management commands**: `mkod versions [--json]`,
  `mkod use <version> [--local]`, `mkod which`, `mkod uninstall-version`,
  `mkod --version`. The dispatcher exports `MKOD_STD`,
  `MKOD_RUNTIME_INCLUDE`, `MKOD_RUNTIME_LIB` and `MKOD_RUNTIME_DLL` for the
  selected folder, so older 1.0 payloads work unchanged.
- **Installer**: installs into `<root>\<version>`, copies the dispatcher to
  `<root>\bin`, adds only `bin` to the per-user `PATH`, migrates an old direct
  version folder on `PATH`, and supports `--root`, `--set-default`, `--list`,
  `--uninstall [version]` and `--uninstall-all`; without `--root` it uses
  `MKOD_HOME` and then `%LOCALAPPDATA%\mkod`, like the dispatcher. `config.json`
  stores the global default; removal of the last version cleans up `bin`,
  `config.json` and the `PATH` entry.
- **Projects pin their compiler**: `markk new` writes `.mkod-version`;
  `markk doctor` reports the active version and selection source.
- **VS Code extension 1.0.1** (same version as MKOD): status-bar version indicator, **MKOD: Select
  Version** (global via `mkod use`, workspace via `.mkod-version`), **MKOD:
  Show Versions**, **MKOD: Install Instructions**, `mkod.version` and
  `mkod.installRoot` settings, watchers on the install root and
  `.mkod-version`, and a missing-version warning with recovery actions.
  Build/Run/Check/New Project and the terminal use the selected version.
- **Extension version parity**: the VSIX is named and versioned like the MKOD
  release (`mkod-1.0.1.vsix`, `mkod.mkod` 1.0.1); an in-place update removes
  obsolete `mkod-*.vsix` packages from the version folder and selects the
  package for the current version.
- **Tests**: `tests/versioning/probe.cpp` (`mkod_probe.exe`), CLI tests
  `test_versioning.ps1` (55 checks), installer tests
  `test_installer_versions.ps1` (21 checks), real-install tests
  `test_real_versions.ps1` (7 checks, SKIP=77 when versions are missing) and
  VS Code Node tests `versioning.test.js` (13 checks); all wired into CTest
  as `mkod_versions*`.

### Fixed

- **VS Code extension failed to register commands (`command 'mkod.runFile'
  not found`).** A missing closing brace in `showMissingWarning()` made
  `extensions/vscode/extension.js` fail to parse, so `activate()` never ran and
  no command was registered. Commands are now registered first, wrapped by an
  error guard, and status-bar/watcher/version-scan failures are logged to the
  **MKOD** output channel without blocking command registration. **MKOD: Select
  Version** is exposed as an editor-title, Explorer-title and context-menu
  button, and the status bar remains clickable.
- **Same-version extension reinstall.** `MKOD-1.0.1-Setup.exe` removes old
  `mkod.mkod-*` unpacked extension folders before installing the current VSIX
  with `code --install-extension ... --force`.
- **Build and test guards.** `extensions/vscode/scripts/check-package.js`
  verifies command IDs, `main`, version 1.0.1, activation events and the actual
  VSIX contents; `activation.test.js` activates the extension with a mocked
  VS Code API (including simulated scan/UI failures). Both run during the VSIX
  build and in CTest.
- **`markk run` / `markk test` on Cyrillic and other non-ASCII paths
  (Windows 10).** `runProgramAttached()` and `runProgramWithTimeout()` treated
  narrow `argv` paths as UTF-8, so `CreateProcessW` could not find a program
  whose path contained characters such as Cyrillic; `markk run` then reported
  `error MK6007: cannot run '...'` even though the executable had been built
  correctly. The driver now builds the wide command line from
  `std::filesystem::path::wstring()`, converts program arguments from the
  active ANSI code page (`CP_ACP`), reports the real Win32 launch error,
  distinguishes a launch failure from a negative program exit code, and falls
  back to `CP_ACP` when displaying non-UTF-8 path strings. Regression test:
  `tests/integration/test_unicode_path.ps1` (`mkod_cli_unicode_path`).

### Changed

- Documentation (`README.md`, `PROMPT_FOR_AI_MODELS.MD`, `VERSION.txt`,
  `VERIFY.md`, `PATCH_NOTES.md`, `PROGRESS.md`) describes the installation
  root layout, dispatcher commands, selection priority and `.mkod-version`.

### Notes

- Interactive VS Code extension flows (status bar, QuickPick, watchers) are
  covered by unit tests on `versioning.js`, mocked activation tests and a VSIX
  build, but not by `@vscode/test-electron`; see `VERIFY.md` section 12.

## 1.0.1 (2026-12-18)

Patch release for MKOD 1.0. Backwards compatible: any valid MKOD 1.0 program
continues to compile and run with both the MSVC and native backends. Both
backends support the complete language and all 42 standard-library modules.

### Fixed

- Fixed: VS Code extension failed to register commands (command 'mkod.runFile' not found).
- **`str` performance / ~45 ms operations.**
  - `std.io` output is buffered (64 KiB for files/pipes, line-buffered for real
    consoles; ASCII fast path; cached console mode/code page; `WriteConsoleW`
    only for non-ASCII console text). `print_line` in a file/pipe dropped from
    ~18.25 µs/line to ~0.25 µs/line (100 000 lines: 1 824 950 µs → 24 964 µs).
  - Floating-point interpolation uses `std::to_chars` fixed(6) instead of
    `std::to_string(double)`/`snprintf`; 100 000 `"{f64}"` interpolations went
    from ~37.4 ms to ~7.1 ms while keeping six fractional digits.
  - Integer formatting uses a small stack formatter (`std::to_chars` helpers),
    no locale or temporary stream.
  - New `std.sb` (`StringBuilder`) gives amortised O(1) append: building 30 000
    bytes took ~67 µs vs ~10.9 ms for repeated `text = text + "abc"`.
- **`u8`/`u16`/`u32`/`u64` were emitted as signed types.** `makeIntType` in
  `compiler/sema/types.cpp` always created `TypeKind::Int`; unsigned types are
  now real `mkod::uN`, fixing unsigned arithmetic/formatting (`std.random` range
  modulo, `u32` Win32 results, `[u8]` arrays).
- **README / reference inconsistencies** documented in 1.0.1: `class` is a value
  type (same as `struct`), the string interpolation example interpolates fields
  (not a struct), ranges are inclusive (`..=` is MK2037), `let` field/element
  assignment quirk, `new`/`delete` wording, `std.process` section, module count.
- **MSVC programs no longer depend on vcruntime/msvcp.** `cl.exe` is invoked
  with `/MT`/`/MTd`; `mkod_rtlib.lib`, `markk.exe`, the installer and
  `mkod_rt.dll` are all built with the static CRT. `dumpbin /dependents hello.exe`
  lists only `KERNEL32.dll`.
- **Clearer MK6005** (no MSVC found) with actionable advice (`--backend=native`,
  Build Tools, `MKOD_VSDEVCMD`, `markk doctor`) and new **MK6007** for native
  unsupported constructs / no available backend.

### Added

- **Level 1 toolchain**
  - `--link=static` (default) and `--link=dll`; own `mkod_rt.dll` +
    `mkod_rt.lib` import library (both static CRT); generated programs copy
    `mkod_rt.dll` next to the executable for `--link=dll`.
  - `markk doctor` prints backends, VsDevCmd path, std/runtime include, static
    library, DLL, import library and readiness.
  - DLL dependency whitelist test (`tests/integration/check_dll_dependencies.ps1`)
    wired into CTest for both link modes.
- **Full native x64 backend** (`compiler/backend/native.cpp`, `--backend=auto|
  native|msvc`): own PE32+ writer with import table (no cl/link/clang/gcc/as).
  Supports the complete language: scalars and f64/f32, strings/arrays/
  `[T; N]`, structs/classes and methods, enums, `match`, function values and
  Windows x64 callbacks, pointers/`new`/`delete`, globals, checked `/` and `%`
  panics, `for-in` over ranges/arrays/strings, interpolation and all 42
  standard-library modules. Native executables import runtime helpers from the
  shipped `mkod_rt.dll` (heavy DLLs delay-loaded) and system DLLs only; no
  MSVC toolchain is required to build any standard MKOD program.
- **P2 standard-library modules** (12 modules, documented in
  `PROMPT_FOR_AI_MODELS.MD` section 14, tested in `tests/std/p2_*_test.mkod`,
  demonstrated by `examples/p2_*_demo.mkod`):
  - `std.term` — ANSI/VT styles, 24-bit/256 colours, cursor movement, screen
    clearing, console size and `enable_vt`.
  - `std.uuid` — UUID v4, time-ordered v7, nil/format/parse/validate/version/
    variant/timestamp.
  - `std.url` — percent encoding/decoding, query parsing/building (`Query`) and
    URL splitting (`Url`).
  - `std.csv` — RFC 4180 parser/writer for `[[str]]` rows, delimiters, quotes,
    embedded newlines, escaping helpers and cell access.
  - `std.crypto` — SHA-1/SHA-256/SHA-512, HMAC-SHA256/512, PBKDF2-HMAC-SHA256,
    constant-time compare, binary-safe variants and random helpers.
  - `std.encoding` — Base64, URL-safe Base64, hex, UTF-8↔UTF-16 and
    UTF-8↔Windows-1251 conversion.
  - `std.xml` — XML DOM parser (`XmlDoc`) with attributes, CDATA, comments and
    entities, plus `escape`/`unescape`/`element` builders.
  - `std.regex` — ECMAScript regular expressions: valid/match/contains/find/
    find_from/find_all/split/replace/replace_all/quote.
  - `std.zip` — stored-method ZIP writer/reader/extractor (`ZipWriter`, list/
    read/extract), readable by Explorer/7-Zip.
  - `std.dialog` — native message boxes, confirm, open/save file and folder
    pickers.
  - `std.clipboard` — clipboard text get/set/clear/append/availability.
  - `std.registry` — registry string/i64 read/write/delete, key/value checks,
    value/subkey enumeration and HKCU app helpers.
- **`markk fmt` / `markk format`** — source formatter (LF, 4-space indentation
  levels, trailing whitespace removal, final newline) with `--check`.
- **`markk lsp`** — JSON-RPC language server over stdin/stdout: initialize/
  shutdown, `publishDiagnostics` (full front-end when the buffer matches disk,
  lexer/parser diagnostics for unsaved buffers), completion, hover, document
  symbols and `textDocument/formatting`.
- **`markk run <file> [args...]`** now forwards extra arguments (including
  flags after `--`) to the built program; `std.args` sees them unchanged.
- **`extern "<dll>":`** DLL import form (no C headers), e.g.
  `extern "kernel32.dll": fn GetTickCount() -> u32`; works in MSVC and native.
- **New standard-library modules** (all documented in
  `PROMPT_FOR_AI_MODELS.MD` section 14, tested in `tests/std/`, with examples):
  - `std.sb` — `StringBuilder` (`create/append/append_char/append_i64/
    append_f64/len/clear/to_str/free` + `append_i32/append_bool/valid`).
  - `std.strings` — trim/pad/repeat/replace_all/split_lines/case, starts/ends/
    contains, `parse_i64/parse_f64/parse_bool` with bool success, `format_f64`,
    hex/bin/oct/dec formatting, `utf8_len`, `is_valid_utf8`,
    `utf8_code_points`.
  - `std.collections` — `StrMap`, `StrI64Map`, `I64Map`, `StrSet`, `I64Set`,
    `I64Stack`, `StrStack`, `I64Queue`, `StrQueue`, typed sort/reverse/binary
    search/unique and min/max/sum.
  - `std.random` — xorshift64* `Rng` and shared stream (`seed`, `next_i64`,
    `range`, `next_f64`), BCrypt secure bytes/hex/i64 and typed `shuffle_*`.
  - `std.datetime` — `DateTime`, local/UTC conversion, ISO 8601 parse/format,
    add days/hours/ms, weekday/day-of-year, diffs, leap year, days-in-month.
  - `std.test` — `assert*` (i32/i64/str/bool/f64 + tolerance), counters,
    `report`, `finish` (0/1), `skip` (77).
  - `std.process` — `run`/`shell`/`run_capture`/`capture`/`start`/`available`
    (CreateProcessW through `cmd.exe /C`).
- `tests/perf/` benchmarks (start, print, interpolation, f64, concatenation,
  StringBuilder, split/join/replace/find, str calls, comparison/len).
- `tests/native/` parity tests (`markk --backend=native` vs `--backend=msvc`),
  including `extern "dll":`.
- `CHANGELOG.md`, `PATCH_NOTES.md`, `VERIFY.md`, `PROGRESS.md`.

### Changed

- Version 1.0.1 everywhere: `MarkK 1.0.1 (MKOD)`, `VERSION.txt`, CMake,
  `MKOD-1.0.1-Setup.exe`, `%LOCALAPPDATA%\mkod\1.0.1`, VS Code extension
  `mkod.mkod 1.0.1` (`mkod-1.0.1.vsix`, repackaged with version selection),
  README, AI reference.
- Installer payload includes `mkod_rt.dll`, `runtime/lib/mkod_rt.lib`, new std
  modules and the 1.0.1 VSIX; `mkod.cmd`/`markk.cmd` stay relocatable.
- README Requirements: Visual Studio is only needed to build the compiler and
  for the optional MSVC backend; no VC++ Redistributable is required.
- `PROMPT_FOR_AI_MODELS.MD`: sections updated for 1.0.1 (backend, doctor, link
  modes, extern DLL form, new modules, diagnostics MK6007/MK6009, corrected
  wording, unified line endings, trailing blank lines removed).

### Performance (100 000 operations unless noted, Release x64, same machine)

| Benchmark | 1.0.0 | 1.0.1 | Notes |
| --- | ---: | ---: | --- |
| `print_line` ×100k → file (internal) | 1 824 950 µs | 24 964 µs | buffered output, 0.25 µs/line |
| `print_line` ×100k → file (wall) | ~1 843 ms | ~1 031 ms | includes disk/process |
| `"x = {i}"` ×100k | 1 321 µs | 1 343 µs | SSO path; unchanged |
| `"x = {f64}"` ×100k | 37 356 µs | 7 095 µs | `std::to_chars` fixed(6) |
| concatenation, 10k appends | 9 650 µs | 10 870 µs | use `std.sb` |
| `std.sb` 10k appends | n/a | 67 µs | amortised O(1) |
| 1 MB split / join / replace | 1 921 / 1 615 / 1 933 µs | 1 226 / 1 143 / 2 179 µs | linear |
| 1 MB find | <1 µs | 1 µs | first match |
| str calls ×100k | 1 418 µs | 1 439 µs | unchanged |
| compare + len ×100k | 307 µs | 347 µs | unchanged |
| hello start (MSVC) | ~4.61 ms | ~2.79 ms | /MT static CRT |
| hello start (native) | n/a | ~3.20 ms | delay-loaded runtime DLL |

(Benchmarks are in `tests/perf/`; timings vary by machine. `clock` uses
`QueryPerformanceCounter` via `std.time.ticks_us`.)

### Known limitations / notes

- The native backend does not parse arbitrary C headers or link arbitrary C
  import libraries through the legacy `extern "C": include ... link ...` form;
  use `extern "<dll>":` imports (no headers) or the optional MSVC backend for
  that case. All MKOD language features and all 42 standard-library modules
  work natively without Visual Studio.
- `std.zip` writes and reads **stored** (uncompressed, method 0) ZIP entries;
  compressed entries produced by other tools are listed but not decompressed.
- `std.dialog` pickers are interactive Windows dialogs (not exercised by
  automated tests; `available()` and constants are tested).
- `markk -g` / `--debug` affects the MSVC backend (`/Zi /Od`); the native
  backend emits release code.
- LSP diagnostics for unsaved editor buffers use the lexer/parser; save the
  file (or open an on-disk file) to get full semantic diagnostics.
- The formatter normalises line endings, indentation levels, trailing
  whitespace and the final newline; it does not re-wrap long expressions or
  reorder declarations.
