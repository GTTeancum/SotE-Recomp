# Modern blaster aiming

Modern on-foot blaster shots converge toward the first collision on the
camera-center ray. First person solves the angle from the current muzzle
to the eye ray's first hit. Third person always uses the native hand position
and solves its own angle. Neither view carries an angle across a switch.
In the centered chase view, the ray can hit Dash before
it reaches his hand. When that happens, the game checks for cover and resumes
the ray at muzzle depth. Empty space uses a finite distant point. Native
projectile collision still blocks shots on nearby cover.

Turn off **First Person Blaster** in Controls to hide the model and use the
original firing position. **Crosshair** independently controls the aiming
marker. External camera mode 9 always hides the marker, including when
you select that view manually. On Xbox, **Invert On Foot Y** reverses Modern vertical aim independently
of flight.

On desktop, choose **Apply** to save control changes. Leaving the page with
unsaved changes selects Apply. Go back or change pages again to keep the
changes for this session only.

Relative mouse movement feeds the same Modern camera yaw and pitch hooks as the
right stick. `on_foot_mouse_sensitivity` in `CONTROLS_MODERN.INI` sets degrees
per raw mouse count, and the Controls menu exposes it as Mouse Aim. Mouse
buttons can be assigned in the binding editor's keyboard/mouse column; Mouse 1
is the default Modern on-foot Fire alias.
An October 2026 process-local comparison in Escape from Echo Base confirms
relative mouse counts turn the rendered Modern view and change pitch. The
neutral and mouse-fed captures are in `build/diagnostics/modern_mouse_idle_modern/`
and `build/diagnostics/modern_mouse_active_counts_visible/`; actual mouse
device feel still needs a playtest.

The centered cyan marker follows the camera-center ray in active Modern on-foot
play. It clears when Modern aiming stops, when focus is lost, and while a menu
or PC movie is displayed. A process-local Escape from Echo Base capture at
`build/diagnostics/modern_reticle_gameplay/frames/present_2800.png` verifies
the marker over gameplay; close/far shot convergence still needs hands-on review.

The camera, body pitch, enemy fire, Classic controls, seeker missiles and thermal
detonators are unchanged by this hook. This initial implementation targets the
standard blaster laser. It does not add target
leading, ballistic-drop compensation or homing after launch.

## Hot-reloaded CONTROLS_MODERN.INI

| Key | Default | Meaning |
| --- | --- | --- |
| on_foot_show_crosshair | 1 | Show the Modern on-foot aiming marker. |
| on_foot_show_blaster | 1 | Show the first-person weapon and use its muzzle. |
| `on_foot_convergence` | `1` | Enable camera-center convergence; 0 also disables magnetism. |
| `on_foot_convergence_range` | `1500` | Empty-space aim distance, 50-5000 game units. |
| `on_foot_magnetism_strength` | `0` | 0=off, 1=full correction toward an eligible visible target; intermediate values blend the directions. |
| `on_foot_magnetism_cone_degrees` | `2` | Target-search half-angle, 0.1-8 degrees. |
| `on_foot_magnetism_range` | `150` | Maximum target distance from camera, 1-500 game units. |

For an initial magnetism experiment, try strength `0.2` and keep the default
cone/range. These are starting values for playtesting, not validated feel presets.
Magnetism uses the native targetable/alive-object pool and requires visibility
from both camera and muzzle. It never moves the camera or changes stick input.
Native exclusions for crates and the special boss object class are retained.

## Integration and checks

The hook runs in the dedicated laser pool allocator `80031FE0` at `800321FC`,
after muzzle placement and before velocity scaling, only for the active Modern
player. The active camera at `800D08A4`
provides its world position and forward basis. Collision uses native `800654A0`
with copied registers and separate guest stack scratch; the player's collision
object is excluded as in the original firing code.

`modern_aim_harness` exercises the real hook with a native-trace test double:
near/far convergence, empty space, preserved speed/origin/registers, backwards
shot prevention, partial/full magnetism, occlusion and cone rejection, INI off,
other owner exclusions, disconnect and Classic isolation.

Set `SOTE_TRACE_MODERN_AIM=1` for spawn/aim telemetry. The centered marker is
implemented; hands-on close/far validation remains in the to-do list.

Validation recorded September 9, 2026: all six CTest harnesses pass. The focused
Echo Base run completed at VI 3600 and recorded 14 corrected laser launches
while turning, at camera-ray hit distances 9.547-94.910 game units. Launch vectors
matched muzzle-to-target directions within the rounded trace precision (maximum
vector difference 0.000261). Magnetism remained off. Evidence and native captures
are in `build/diagnostics/convergence/final/`; `shot_audit.json` records each shot.
Magnetism selection/occlusion is validated in the harness, with hands-on tuning
still pending. An October 2026 process-local virtual-pad route passed RT,
left-stick motion, and right-stick aim through the production frontend mapping
and produced a corrected blaster launch in Escape after dismissing the
communicator (`build/diagnostics/modern_virtual_pad_aim_trace/`). Physical
device feel and close/far playtesting remain unverified.

A further process-local Escape run passed right-stick motion and RT through
the production pad path. A neutral shot converged on nearby geometry at
30.025 game units. Turning toward the distant tunnel opening and pitching
up produced a corrected shot at 151.624 game units; the shot vector was
1.17 degrees from the camera-center ray after accounting for the muzzle
offset. Native captures show the shifted view, centered marker, and reduced
laser ammo (`build/diagnostics/modern_aim_opening_sweep_20261007/`). A
second turn found geometry at 67.896 units. The trace verifies launch
geometry, not visible impact or physical controller feel. An earlier full
upward tilt hit the Escape Base ceiling and supplied no distant-shot trace
(`modern_far_aim_up_20261007/`).
