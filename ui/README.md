# prism-ui

PrismVJ's app: the Qt 6 UI that replaced the Electron editor (docs/cpp-port-plan.md, stage 3).
It starts `prism-engine`, talks to it over the control pipe
(docs/engine-protocol.md) and keeps the project and transport with the stage 2
C++ ports in `engine/src/logic` (`createProject`, `validateProject`,
`serializeProject`, `Transport`).

## Status

- Main window, from the top: the menus; the clip bank; the crossfader and the
  decks; the transport bar (beat, tempo with nudging and tapping, resync,
  pause, undo, beat snap, blackout, output, record); then side by side the
  output and preview monitors, the composition, layer or group, the selected
  clip, and the browser (Files, Effects, Sources, Control) over a box that
  explains what is under the pointer. The splitters between them cannot
  collapse and are remembered (`QSettings`, organization `PrismVJ`,
  application `prism-ui`); View → Reset layout puts them back.
- Look (`theme.cpp`): one `QProxyStyle` draws every slider, button, box, tab
  and scroll bar of the application in charcoal and mint, pink for sound; no
  style sheets. The measures (88 px columns, 89 px layers, 23 px rows) are
  checked by `layoutFollowsTheReference`. `rows.cpp` has the section heads,
  rows and titles of the inspectors, `workspace.cpp` the bars and panels.
- Program monitor: `monitor.subscribe { view: "program" }` at the preference's
  rate (15, 30 or 60 fps; 60 unless changed), through shared GPU textures where it can: a
  `QRhiWidget` on Direct3D 11 opens each `monitor.frame` handle on Qt's own
  device, copies it into its colour buffer and sends `monitor.release`. The
  window is then drawn once for each of those frames, with everything else
  that has changed (`MainWindow::drawWindow`): drawing it more often has to
  wait for the display, and the whole interface with it. It
  falls back to the engine's CPU frame ring when the window is hidden or
  offscreen, the engine runs on WARP (its textures live on another adapter),
  or "Shared GPU textures" is off in Preferences.
- Clip bank (`clip_grid.cpp`): the composition's row (clear, bypass, master,
  speed) with the column heads, then a row per layer with its strip: eject,
  bypass, solo, blend mode, the M, A and V faders, the crossfader bus, and
  what plays with its position. A click on a picture triggers the clip
  through the C++ transport, on its name selects it, and an empty slot
  clears the layer; what plays is outlined. Groups have a row of their own
  that folds. Clips, files, sources and effects can be dragged in.
- Pictures of clips: `clip.preview` draws the thumbnails one at a time (again
  when a clip's looks change). The preview monitor shows the selected clip
  where it plays or else playing for itself, as `monitor.subscribe { view:
  "preview" }` at the monitor's rate where the program monitor has shared
  textures, and elsewhere from `clip.preview` 20 times a second. Cameras, displays, Spout and NDI clips are never opened for a
  picture. Sound is drawn over them, and behind the clip's playhead, from
  `audio.waveform`.
- Ableton Link (`link_session.cpp`, the LINK button): tempo and beat shared
  with other programs, and with a right click starting and stopping too. Needs
  the native/link/vendor submodule (or `-DPRISM_LINK_DIR`); without it the
  button is hidden. The test uses a stand-in session, never the network.
- Effect presets (`effect_presets.cpp`): "P." on an effect saves, applies and
  deletes them; the browser lists them under their effect.
- Movie decoding (Preferences): automatic, CPU or graphics card, passed to the
  engine as `--video-decoder`.
- Inspector: name, opacity, blend mode (from the catalog), bypass and solo of
  the selected layer. Edits go to the engine as one `project.patch` per
  display frame; a new or opened project, or a `project.resync`, sends
  `project.load`.
- Deck tabs under the clip bank (switching is a patch; "+" adds a deck) and a
  layer header menu: add above or below, duplicate, move up or down, remove,
  through the composition port (`engine/src/logic/composition.cpp`).
- Layer effects (3B): the inspector lists the selected layer's video effects
  with enable boxes; Add opens the effect browser (the catalog by category,
  with a search field, legacy effects left out); Remove, Up and Down edit the
  stack. The selected effect shows its opacity, blend and parameters (float,
  int, bool, choice, color and point controls from the catalog definition).
  Every edit is a `project.patch` operation (`insert`, `remove`, `move`, `set`
  under `layers/<id>/effects`). The inspector scrolls.
- Toasts for engine `error` events, once per key; preferences (engine path,
  GPU adapter, monitor rate); open and save projects. File dialogs avoid the
  native ones when `PRISM_UI_TEST` is set.
- One `transport.frame` per engine frame, about 5 ms before it (`scheduleTick`),
  with the time it is for: the engine moves the clips on from there by itself.

- Groups (3B): the layer menu makes a group, joins the group of the row
  above, leaves a group or ungroups (composition port); grouped rows read
  "Group › Layer". The inspector's Group section edits the group's opacity
  and its own effect stack (`groups/<id>/effects`).
- Clips (3B): clicking a clip selects it as well; the inspector's Clip section
  edits its name and its own effect stack (the same controls, under
  `layers/<id>/clips/<deck>/<clipId>/effects`). An empty slot or another deck
  clears the selection.
- Settings (3B; `property_panel.cpp`), in sections that remember whether they
  are open. Clip: the playhead (dragging seeks), in and out, Timeline or BPM
  Sync, direction, play mode, speed, length or beats, BeatLoopr and cue
  points (Shift+click sets one); how it launches; opacity, fit, channels; a
  generator's own parameters (`param_control.cpp`, shared with the effects).
  Layer: master, crossfader bus, mask mode, transition time and mode,
  autopilot, locks. Group: blend, bus, speed, bypass, solo. Composition:
  video, crossfader with its blend and curve, blackout, speed, tempo, beat
  snap, size. Each has its transform (positions in pixels) and eight
  dashboard dials. Numbers come from the model's parameter tables and all
  have a "~". Also the crossfader's A and B buttons (fade, jump, jump and
  return, cut), label colours, a picture of a clip, SMPTE transport (the
  timecode input is chosen in Preferences, as is the external audio input),
  and the cameras, displays, Spout and NDI senders live sources can show.
- Editing clips: cut, copy and paste (Ctrl+X, C, V, or the Clip menu) within and
  across decks; a cut clip that plays goes on where it lands. Shift+click
  selects a range in a layer, whose clips then take edits, copies and Delete
  together. A clip on every deck is shown on each, over what the deck has: the
  covered clip is a small picture in the corner that can be selected and
  dragged out. Locked layers keep their clips. Clips that play while held stop
  when the mouse lets go.
- Masks: a picture over a clip, layer, group or the composition, inverted or
  off, and the order of mask, effects and transform. A clip can leave out its
  picture or sound, or take a sound file that gives it its length.
- Number fields take sums ("1920/3", or "/2" of what is there); the arrows nudge,
  with Shift ten steps.
- An effect clicked in the browser shows over the composition in the preview
  monitor before it is added. Dropped on an empty slot it makes an effect clip.
- Composition → Play every clip: backwards, forwards or randomly, once or for
  every clip from then on. Snapshots are added to the bottom layer.
- Sources (3B): a clip slot's context menu imports media or an image sequence, and adds a generator source (the
  source browser: the catalog's sources by category, with search) to an empty
  slot, replaces a clip or removes it; each is a `set` patch on
  `layers/<id>/clips/<deck>/<column>`, and the playing clip stops first.
- Projects: undo and redo (whole-project steps, as in the Electron app; a drag
  is one, what plays and which deck shows are left alone), Save and Save as
  (written beside the file, then renamed), a question before unsaved work
  goes, and a recovery copy in the profile that the next start offers when
  the last one did not close properly. The clip's File section replaces its file, and
  Composition → Find missing media… looks for moved files by name.
- Sending the composition over Spout and NDI® (Output menu, remembered).
- Recording and snapshots (Output menu; Ctrl+R, Ctrl+Shift+P, the APC40's
  Record): into the folder, format and frame rate from Preferences. Closing
  the window completes a running recording first.
- Files browser (3B), the first tab of the browser: a folder's images and movies (other
  files hidden); double click or "Add to layer" puts the file in the selected
  layer's first empty slot. Every image and movie clip of the project goes to
  the engine with `media.prepare` after connecting and after loads or slot
  changes; files it cannot open become toasts. Stills, GIFs, image sequences
  and HAP/DXV movies decode natively; other codecs wait for FFmpeg (1D).
- Animation (3B): "~" buttons beside the layer's opacity and every float,
  int, bool and choice effect parameter open the animation editor, the fields of the Electron
  animation strip (`reference/ui/animation-strip.js`): Timeline, BPM Sync, Clip
  Position (clip parameters only), Audio Analysis (source by panel, low,
  middle or high band, response, gain, fall) and Dashboard (dial) modes; the
  curve, including an envelope edited with the mouse (click adds a point,
  drag moves it between its neighbours, right click removes it) and stepped
  output; direction, play mode, seconds or beats (with ÷2 and ×2), speed (BPM
  steps in BPM Sync), in/out points, phase, range and invert. A preview draws
  the curve (`logic::shapeValue`) with the in/out window. Each frame the UI
  runs `logic::applyAnimations` on a copy of the project and sends the
  animated values as `transport.frame` params by patch path; stored values
  stay. Audio Analysis reads the spectra of what the engine plays: the window
  subscribes to the ones the current animations need (`spectrum.subscribe`)
  and reads them from the status block (`engine_status.cpp`).
  An animated parameter shows a strip below it (`animation_strip.cpp`): the
  curve or envelope with a live playhead, direction, play mode, length,
  speed and an in/out bar; a dashboard dial's meter; or the spectrum an
  Audio Analysis animation follows, where dragging chooses the frequency
  range. Edits in the strip do not restart the animation.
- Keyboard shortcuts (3B), in the Control tab: choose a target (the
  composition's and the selected layer's parameters, column triggers, clearing
  a layer or everything) and a mode, press "Assign key", then the key. Keys
  then go through `logic::ShortcutEngine` (`engine/src/logic/shortcuts.cpp`,
  the port of `reference/ui/shortcuts.js`: toggle, hold, trigger, set, relative and
  value modes, "selected" targets, actions), never while typing in a field;
  values it writes become patches. OSC and DMX shortcuts are learned the same
  way (the source selector: the next OSC address, or the first DMX channel that
  moves by more than 8), with value and relative modes for faders and
  encoders. MIDI shortcuts too: learning takes the next cc, pitch bend or
  note press (a note off waits), and `ShortcutEngine::handleMidi` (the port
  of `handleMidi`, checked against `ShortcutManager` in `spec-parity`) runs
  them, with two's-complement relative encoders. Feedback (`syncFeedback`)
  sends changed values back as note/cc messages to the shortcut's device, or
  to every output. MIDI comes from `midi_io.cpp`: winmm on Windows (no extra
  library), every input and output opened and rechecked every two seconds;
  other platforms report MIDI as unavailable for now. Preferences turn MIDI
  input on (learning a MIDI shortcut also does) and can sync the BPM to MIDI
  clock (`MidiClock`, 24 pulses a beat over two beats).
- OSC and DMX input (Preferences): the engine's `osc.input` and `dmx.input`.
  An OSC message goes to an OSC shortcut, else to the Resolume address tree
  (`logic::applyOSC`, the port of `reference/controls.js`: clip and column triggers,
  layer and composition parameters, selection), whose edits send the project
  whole. DMX frames drive DMX shortcuts.
- Pro DJ Link panel (3B), in the Control tab: joins the CDJ network through the
  engine (`prolink.start` with the chosen device number, `prolink.stop`) and
  lists its players from `prolink.state` events (state, BPM, pitch, beat in
  bar, playhead, track from the player's database, master/on air/sync), with
  a beat indicator from `prolink.beat`. `ProLinkFollow` (the port of
  `followProLink`) takes the master's tempo and beat, and plays the clips that
  tracks are mapped to ("Map track to selected clip"), at the track's position
  and pitch. It joins again at the next start when it was joined.
- DMX and OSC output, in the Control tab (`control_outputs.cpp`): the fixtures
  of `project.dmx`, sampled and sent by the engine (`dmx.output`), and the
  values of OSC shortcuts sent back to a controller. DMX is only ever turned
  on by hand: opening a project sends nothing.
- While a shortcut is learned, a click on a control chooses what it drives
  (`MainWindow::shortcutTarget`); the list has the same targets. Below the
  table: this one or the selected one, mode, range, invert and feedback, and
  presets that keep all shortcuts for other projects.
- Interface settings (Preferences): whether triggering selects the clip, the
  volume controls, and a transport and transition beside each layer's strip
  (off, as in the reference layout).
- Project sections (`logic::registerProjectExtension`): the output setup, DMX
  and track triggers are normalized and kept when a project is opened, saved,
  undone or rebuilt. A section that is not registered is dropped.
- ISF shaders (3B): the effect and source browsers import ISF `.fs` files
  or a folder (and its direct subfolders, as `reference/node/isf-library.cjs`
  reads them, with matching `.vs` files and the IMPORTED images inside the
  folder as data URLs). `logic/isf_parse.cpp`, the port of `reference/fx/isf.js`
  (`tests/isf.test.mjs` runs on it, and `spec-parity` compares whole
  translations), turns each into an effect, generator or transition; the
  browser lists warnings and errors, and Remove forgets an import. Imports
  are remembered in the settings and read again at startup, and the engine
  gets them with `fx.define` whenever it starts (`fx.remove` on Remove).
  Transitions are offered as blend modes, clip transitions and the
  crossfader's blend.
  "ISF Library…" searches editor.isf.video (`isf_online.cpp`, the port of
  the Electron app's `isf-online.cjs`): text, category and sort, a type filter,
  thumbnails, "Load more", "Open on editor.isf.video", and Install, which
  saves the shader and its bundled images under `<profile>/ISF Library/<id>/`
  and registers it as `isf:web-<id>` with its credit and link; installed
  shaders load again at startup and Remove uninstalls them. Responses are
  checked as the Electron client checks them (ids, sizes, no redirects).
  `PRISM_ISF_API` and `PRISM_ISF_IMAGES` point it at another host; the UI
  test uses a local stand-in, never the real site.
- Audio (with the engine's 1E mixer): Preferences → "Audio output" sends
  `audio.config` with the default device each time the engine starts (on by
  default, off in automated runs so tests never open the sound device).
- Sound files (wav, mp3, flac, m4a, aac, aiff, ogg) go into the clip bank
  like movies, and a file just placed gives its clip its true length.
  Level meters (`level_meter.cpp`) show the master in the status bar and the
  selected layer and the composition in the inspector.
- Volume, pan and audio effects (3B; `audio_controls.cpp`): the inspector has
  them for the layer, its group, the clip (volume up to 4×) and the
  composition (`masterVolume` up to 4×), and the composition's video effects
  too. Audio effect stacks are the video ones with the catalog's 19 audio
  effects: add, remove, reorder, enable, parameters and their animation,
  sent as patches under `<owner>/audioEffects`.
- Advanced Output editor (3B), Output → Advanced… (Ctrl+Shift+A):
  `output_editor.cpp`, after the Electron app's output/editor.js. A tree of screens with
  their slices and masks; the Input Selection stage (over the program
  monitor) and the Output Transformation stage, both in `output_stage.cpp`.
  Transform mode moves, scales and rotates the selection, one item or
  several (Shift+click or a dragged rectangle) in a shared frame; Edit points
  mode moves corner pins, grid and bezier warp points (through the
  corner-pin homography) with their tangents, and polygon, mask and slice
  mask points with their bezier handles (Alt moves one side); a double click
  adds or removes a point. Draw places a polygon slice or a mask point by
  point. Drags snap to edges and centres (Ctrl: freely), Shift constrains,
  arrows nudge, the wheel zooms and the middle button or Space pans.
  Properties: screen name, device (virtual, Spout, NDI or a display, one
  screen per display, the mapping rescaled with the size), size, delay,
  black level and colour; slice name, solo, bypass, source (composition, a layer or a group), input rectangle, rotation,
  flips, slice mask, warp mode and grid size (re-sampled like `resizeWarp`),
  blend, soft edges and colour, and output = input / input = output; mask
  name, invert, curved or straight points and preset shapes.
  Add, duplicate, delete and reorder; undo and redo (100 steps; a click that
  only selects adds none); presets in the settings; JSON import and export
  (checked by `normalizeOutputConfig`, the port of `output-model.js`,
  which also runs after every edit). Edits go to the project as
  `advancedOutput`; "Outputs on" sends `output.open` (the engine then follows
  every edit), and test card, identify and FPS go out as `output.options`.
  Displays come from the engine (`displays.query`, kept current by
  `displays.changed`), which opens the output windows; one closed with
  Escape is reported. The Output Transformation stage shows the mapped
  picture (`output.preview`), and virtual screens can be slice sources.
- HAP converter (3B), a window under PrismVJ → HAP Converter: add movies, pick HAP, HAP Alpha,
  HAP Q or automatic (HAP Alpha when a sampled frame is really transparent,
  as the Electron converter checks), source or custom size with fit, fill or
  stretch, frame rate, and where the files go (beside the source, a subfolder
  named after the format, or a chosen folder). ffprobe reads each file and
  ffmpeg encodes two at a time with progress, into a hidden `.part.mov`
  renamed when done; names are numbered, never overwritten. Settings, filter
  chains and arguments come from `logic/hap_convert.cpp`, the port of
  `reference/node/hap-converter.cjs` (checked against it in `spec-parity`). FFmpeg
  is found as the Electron app found it (`PRISM_FFMPEG_PATH`, the app's
  `tools` folder, `C:\ffmpeg\bin`, PATH); the release zip has it in
  `tools`. Folders and dropped files work too; a
  numbered still stands for its image sequence, played at a chosen rate. The
  selected file shows a picture at any position and a bar to convert only a
  part of it; sound can be kept as 16 or 24 bit at a chosen rate, or left out.
- Controllers (3B), in the Control tab: the Akai APC40 (first generation) and
  APC20 are found by name, put in host mode (SysEx, also in `midi_io.cpp`)
  and mapped to the clip bank, layers, crossfader and dashboard dials with
  their lights following, through `logic/apc_manager.cpp`
  (`controllers.cpp`). Learned MIDI shortcuts go first. Tested with
  simulated messages, not with the hardware.
- Startup rules (3C, those the Electron app's `startup.test.mjs` checked): test and
  debugging launches (`PRISM_HEADLESS=1`, `PRISM_TEST_DATA`,
  `NODE_TEST_CONTEXT`, `CI`, `--headless`, `--inspect*`,
  `--remote-debugging-*`) keep the window hidden and never show a dialog;
  failures are logged and end with exit code 1. The log is
  `<profile>/logs/prism-ui.log` (with the engine's stderr); `PRISM_TEST_DATA`
  replaces the profile and also holds the settings then.
  `--profile <folder>` chooses the profile (settings, logs, the ISF Library)
  without making the launch an automated one.
- Launcher (3C): `Launch PrismVJ.cmd` (`scripts/launch.ps1`) starts
  prism-ui from `release\prismvj` (`cmake --install <build> --prefix
  release\prismvj`, or an extracted release zip; then `release\prismvj-qt`;
  `PRISM_UI_PACKAGE` names another folder), with the profile beside the
  project (`<project>-data/profile`, the one the Electron app used), hidden
  and `--headless` for automated launches, `--adapter` from
  `PRISM_ENGINE_ADAPTER`, and an "already running" check for that profile.
  `tests/launcher.test.mjs` launches a copy of the script against the
  installed build (CI runs it after the package test).
- Packaging (3C): `cmake --install` gives a folder with prism-ui, Qt's DLLs
  and plugins (windeployqt through Qt's deploy script), `prism-engine` (from
  `-DPRISM_ENGINE_BINARY`) and `catalog/fx-catalog.json`. `--smoke-test`
  starts the engine, waits for live frames and prints a JSON line. `scripts/package-qt.mjs <folder>`
  (`npm run package -- <folder>`) adds ffmpeg and ffprobe in `tools` (from
  `--tools` or the folder of `PRISM_FFMPEG_PATH`) and the licenses (PrismVJ's,
  the Qt notice in `ui/licenses`, the adapted code in `licenses/`, Ableton
  Link and asio, FFmpeg, Diligent Core and the shader tools it builds in) and
  writes `PrismVJ-<version>-win-x64.zip`. CI builds it, runs both test
  suites, signs prism-ui and prism-engine when a certificate is set, makes the
  zip, uploads it as `PrismVJ-win-x64` and publishes it for a version tag.
- Electron is gone (3C): the shell, the web UI, its tests and its packaging
  were removed. The JavaScript the C++ was checked against is in
  `reference/`, for the tests and the catalog export.

Not yet: MIDI on macOS and Linux (3B), and a Linux build of the app (the
engine's Vulkan layer comes first).

## Measuring

- `PRISM_UI_LATENCY=1 prism_ui_tests latency`: from a MIDI note to the frame with
  its clip.
- `PRISM_UI_SOAK_MINUTES=120 PRISM_UI_SOAK_MEDIA=<three 1080p movies> PRISM_UI_SOAK_LOG=<file.csv> prism_ui_tests soak`:
  the stability run of docs/ACCEPTANCE.md, one line a minute. Nothing is shown
  or heard. `PRISM_UI_SOAK_PACE=5` fits five of its seconds into one, to find what happens rarely; `PRISM_UI_SOAK_SAMPLES=<file>` writes every sample with its time; `PRISM_UI_SOAK_RECORD_EVERY=20` makes a recording every 20 seconds
  instead of every 5 minutes. A run of 30 minutes or more fails when a frame is
  late after the first minute, or when memory or handles keep growing.
- `PRISM_UI_PICTURES=<folder> PRISM_ENGINE_ADAPTER=hardware prism_ui_tests pictures`: takes the pictures of the main README
  again (docs/screenshots) from docs/examples/Neon Nights.prismvj, in about a minute. The converter's needs
  `PRISM_FFMPEG_PATH`, the ISF Library's goes to editor.isf.video. It needs the `windows` platform for the fonts and the live monitors.
- `PRISM_UI_PACING=<count60.mp4> PRISM_ENGINE_ADAPTER=hardware prism_ui_tests pacing monitorPictures`: whether
  the output shows one movie frame after the other while the interface is busy,
  and whether the monitor gets the pictures announced to it. `monitorsKeepUp`,
  with `QT_QPA_PLATFORM=windows` (it opens a window), counts the display's
  refreshes that show nothing new. The movie has its frame number as stripes:
  `ffmpeg -f lavfi -i "color=black:s=1280x720:r=60:d=8,geq=lum='255*mod(floor(N/pow(2,floor(X/160))),2)':cb=128:cr=128" -pix_fmt yuv420p count60.mp4`

All need `PRISM_ENGINE_PATH`.

## Build

Qt 6.5 or later with MSVC 2022 (6.10.3 is what it was built with):

```powershell
cmake -S ui -B build-ui -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:/prismvj-sdk/Qt/6.10.3/msvc2022_64
cmake --build build-ui
```

Run with Qt's `bin` on `PATH` (or after `windeployqt`):

```powershell
build-ui/prism-ui.exe --engine <path to prism-engine.exe>
```

Or install a folder that runs on its own:

```powershell
cmake -S ui -B build-ui -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:/prismvj-sdk/Qt/6.10.3/msvc2022_64 -DPRISM_ENGINE_BINARY=<prism-engine.exe>
cmake --build build-ui
cmake --install build-ui --prefix <folder>
```

The engine is found from `--engine`, `PRISM_ENGINE_PATH`, the preference, or
next to `prism-ui`; the catalog from `--catalog`, `PRISM_CATALOG`,
`catalog/fx-catalog.json` next to it, or the source tree.

## Tests

`prism_ui_tests` (QTest) re-expresses the layout rules of
`tests/ui/reference-layout.spec.js` and `workspace.spec.js` (panes visible,
ordered and not overlapping at 1360×900, 1920×1080 and the minimum size; the
split remembered), and checks the clip bank, deck tabs, the layer menu, the inspector and effect
stack (and the patch operations they queue), the effect browser, the slot menu and sources, the Clip section, groups, the files browser, animation, keyboard, OSC and DMX shortcuts, OSC control, the Pro DJ Link panel,
toasts and
project files. With `PRISM_ENGINE_PATH` set it also starts a real engine
(`PRISM_ENGINE_ADAPTER`, default `software`) and waits for live 1280×720
frames, then sets every layer's opacity to 0 and waits for a black output that
arrives through `project.patch`, without another `project.load`; then it places a Solid Color clip and checks the engine renders its
colour and a clip effect on it, animates the layer's opacity to 0.5
and checks the half-bright output, the same through a group's opacity, places a PNG through the files browser
and checks it is decoded and rendered, fades the composition out and in
with OSC over UDP through the engine's `osc.input`, adds a threshold effect with a black high colour to every layer and waits for
the engine to render the output black; and it joins Pro DJ Link on local
ports and sends real announce, status and beat packets from a fake player.
Run on the `windows` platform with `PRISM_ENGINE_ADAPTER=hardware`, the whole
live test goes through shared textures (the pixel checks read the frames back
from the GPU); offscreen or with WARP it uses the ring.
`PRISM_UI_SCREENSHOT=<file.png>` saves a picture of the window during that
test.

```powershell
$env:QT_QPA_PLATFORM = 'offscreen'; build-ui/prism_ui_tests.exe
```

`tests/qt-package.test.mjs` checks an installed folder (`PRISM_UI_PACKAGE`):
it runs `--smoke-test` with Qt removed from `PATH` and expects live
1280×720 frames from the engine beside prism-ui and the log under
`PRISM_TEST_DATA`, and that a missing catalog ends with exit code 1 and a
logged error instead of a dialog.
