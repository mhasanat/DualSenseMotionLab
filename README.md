# DualSense Motion Lab

A standalone Windows toolkit for studying exercise with one handheld DualSense. The Phase 1 recorder captures raw inertial streams and operator markers. The separate squat counter runs an experimental detector live and saves the data for replay.

## Build and connect

From the lab directory in PowerShell, build with MSYS2 UCRT64 GCC and SDL3. For a custom installation, pass the UCRT64 directory with `-Ucrt64`. The build copies `SDL3.dll` and its `libiconv-2.dll` dependency into `build` so both apps can launch from Windows Explorer. Offline analysis uses Python 3.12 or newer and its standard library.

~~~powershell
.\build.ps1
.\build\DualSenseMotionLab.exe --list
~~~

Connect the DualSense over USB or Bluetooth. The list shows the SDL instance ID, connection type and availability of both sensors. If several controllers are connected, use the reported ID with `--device`. SDL instance IDs can change on reconnect. If motion sensors are missing, check for virtual-controller software or try a USB data cable.

## Run the squat counter

Double-click [Start Squat Counter.cmd](Start%20Squat%20Counter.cmd) and wait for **DualSense connected**. Hold the controller naturally with both hands. Press **X (Cross)** on the DualSense or click **Start session**. Stand still through the roughly four-second countdown. Begin when the phase reads **Standing**. Each accepted rep adds one to the large counter and plays a short tone.

Use [Start Recomp Squats.cmd](Start%20Recomp%20Squats.cmd) for the opt-in Windows bridge with your existing Ring Fit Recomp build. In a squat exercise, check that holding and releasing **Left Ctrl** moves the emulated leg. Start a lab session and calibrate in a standing grip, then switch to the game while upright. The bridge sends the default squat input when `ringfit.exe` is in the foreground. Begin with one normal squat and one comfortable bottom hold. Compare the game's response with the saved rep, focus, and key events.

| Action | DualSense | Keyboard | Window |
| --- | --- | --- | --- |
| Start or stop and save | X (Cross) | Space | Start session / Stop & save |
| Zero the large display | Triangle | R | Reset counter |
| Exit and save any open take | Circle | Esc | Exit |
| Add one actual rep | R1 | A | Actual +1 |
| Mark a timed rep end |  | T | Mark rep end |
| Subtract one actual rep |  | U | Actual -1 |
| Confirm zero actual reps |  | 0 | Set actual 0 |
| Report a missed rep | D-pad Up | M | Report miss |
| Report a false detection | D-pad Down | F | Report false |

Enter the number of reps you actually completed while the session is still open. An observer with the lab window focused can press **T** when you finish standing after each rep. Each mark adds to the actual total and saves the rep-end time. If you're entering the total at the end, use **R1**, **A**, or **Actual +1**. Mark a miss or false detection shortly after it happens when practical. The feedback buttons timestamp the report independently of your actual-rep tally. Reset clears the big display. The session total still includes all detections and is the value used for comparison.

### First physical experiment

Use one session per row and keep the initial settings fixed across the runs. Start and calibrate standing still each time. After each rep, stand upright long enough to observe the count or hear the tone. At the end of the block, wait two seconds, enter your actual total, and stop to save.

| Session | Movement | Actual target |
| --- | --- | --- |
| Normal | Comfortable pace, with a brief standing gap each time | 5 |
| Slow | About three seconds down and three seconds up | 3 |
| Fast | Brisk controlled reps, standing fully between reps | 3 |
| Hold | Pause at the bottom about three seconds, then stand | 3 |
| Standing control | Stand still, then tilt the controller and make a few small hand movements | 0 |

Record the actual number completed even if it differs from the target. For the control session, click **Set actual 0**. Holding the controller as you ordinarily would is the behavior under test. With an observer, have them log when you finish each rep. A self-entered total can reveal count differences and operator reports can flag individual errors. A matching total can still hide a miss and an extra detection. The displayed phases are motion estimates, and the travel values describe the controller.

The 20-second standing control is timed by you. A zero counter and silence are the expected result. Press **X (Cross)** to save and keep the window open, or **Circle** to save and exit.

### Review and tune

Each session is saved in `recordings/<session-id>/`. It includes the Phase 1 raw sensor log, timed detection and feedback events, the exact `squat.ini` used, and `summary.json` with actual and detected totals. Miss and false reports carry the time you pressed the control. The green graph shows filtered vertical acceleration and the amber graph shows estimated vertical speed.

~~~powershell
python .\lab.py squat-replay ".\recordings\<session-id>"
Copy-Item .\squat.ini .\squat-experiment.ini
# Edit squat-experiment.ini, then compare on the same raw recording.
python .\lab.py squat-replay ".\recordings\<session-id>" --config .\squat-experiment.ini
.\build.ps1 -Test
python -m unittest discover -s tests
~~~

Replay defaults to the settings saved with the take and reports whether its phase and detection events agree with the original live events. A supplied settings file overrides that snapshot. Edit the lab's `squat.ini` to use different settings live at the next Start. The detector estimates world-up from a stationary accelerometer vector and propagates it with gyro readings after subtracting the standing bias. It projects acceleration onto this estimate, subtracts baseline gravity, then filters and integrates the result over each candidate. Its state machine requires descent, bottom, ascent, and a sufficiently large return before counting. Speed hysteresis, braking evidence, and a short re-arm interval limit repeated events after a single candidate. A sensor interruption clears the candidate and requires a fresh standing calibration.

Run `python .\lab.py squat-benchmark .\recordings --leg` to check saved live event reproduction and compare the current experimental detector across complete recordings. Pass `--config` once per settings file to compare versions. Use `--leg` with peak-enabled configs to include proposed crouch counts. A replay error or a mismatch with a saved live event log gives the command a nonzero exit code.

Add `--score-timing` to `squat-replay` or `squat-benchmark` for one-to-one scoring with observer marks or video labels. The default window is 500 ms on either side of each rep end. Use `--score-timing 300` to choose a 300 ms window. To label a synchronized video, add `squat_rep_end` rows to the take's `annotations.csv`, with columns `start_ns,end_ns,label,source,notes`. For a point label, set both timestamps to the elapsed nanoseconds at the rep end.

Use `--config .\squat-peaks.ini` with `squat-replay` to compare the experimental detector, or run `& '.\Start Squat Counter.cmd' --config squat-peaks.ini` to try it live. The window shows **Experimental Peak Detector** when that mode is selected. It uses acceleration peaks to find the bottom and braking regions, checks the motion between them, and carries the samples after braking into the next rep.

The experimental settings also enable hold recovery. After a descent and a steady interval at the bottom, the detector can return from a tentative ascent to **Bottom / holding** and evaluate the eventual rise from that point. `peak_hold=0` selects the earlier peak detector for comparison.

## Record a stationary reference

Set the controller face up on a level, steady surface. Start the timed capture from the keyboard while keeping the controller still. Ten seconds is the default. Use `--seconds 60` to measure a full minute.

~~~powershell
.\build\DualSenseMotionLab.exe --headless --calibrate --participant p01 --protocol pilot-v1
python .\lab.py calibrate ".\recordings\<session-id>"
~~~

Replace `<session-id>` with the directory name printed by the recorder. The report excludes the first second by default, checks for motion, and estimates gyro bias and the face-up acceleration vector. `--settle-seconds` changes the excluded time. Record a new reference after changing controllers or transport. A second reference at the end of a longer recording block can help quantify drift.

## Collect exercise takes

Double-click `Start Guided Take.cmd` after building, or run the guided take from PowerShell:

~~~powershell
.\build\DualSenseMotionLab.exe --guided --participant p01 --reference "<session-id>"
~~~

The window walks through standing still, one squat, a short rest, three squats, and a controller-only tilt. Click Start, press the controller's Start button, or press Space. Confirm each movement with the on-screen Done button, Cross or Enter. The take saves after the last confirmation and includes prompt and confirmation times.

For an open-ended take, run the recorder without `--guided`.

~~~powershell
.\build\DualSenseMotionLab.exe --participant p01 --protocol pilot-v1 --trial squat --grip natural-two-hand --reference "<session-id>"
~~~

Space or the controller's Start button starts and stops a take. M or Cross records a sync point. Number keys 1 through 9 mark standing, squat, squat hold, walk, jog, run, hand motion, transition and trial end. Use an observer or video for ground-truth timing if operating the controls would affect the motion being measured.

For a fixed-duration take, pass `--headless --seconds 30`. Add `--armed` to start with the controller's Start button within 120 seconds and allow that button to finish early. Each take gets its own directory under `recordings`. The console prints the path when recording starts.

## Inspect and replay

~~~powershell
python .\lab.py inspect ".\recordings\<take-id>"
python .\lab.py replay ".\recordings\<take-id>" | Set-Content -Encoding ascii ".\recordings\<take-id>\replay.jsonl"
python .\lab.py replay ".\recordings\<take-id>" --algorithm .\first.py --algorithm .\second.py
~~~

`inspect` reports sample counts, observed rates, timing irregularities, queue delays and signal statistics. `replay` delivers the original event order without wall-clock waits. Each trusted algorithm file defines `run(session)` and returns a JSON-serializable result. Use `session.events()` to iterate the recording and `session.annotations()` to read optional reference labels.

~~~python
def run(session):
    counts = {"accel": 0, "gyro": 0, "marker": 0}
    for event in session.events():
        counts[event.kind] += 1
    return counts
~~~

Git ignores recordings, build outputs, Python caches, and local research notes. `--simulate` supplies explicitly identified synthetic data for exercising the recorder without a controller.
