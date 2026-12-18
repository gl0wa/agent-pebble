# AgentPebble device guide

AgentPebble shows which coding tasks are running, which ones need you, and how much of each provider's quota you've used. This guide covers firmware **0.3.2**, including the Waveshare power controls. The device screenshots come from the desktop simulator running the firmware UI with fictional tasks. The browser screenshots show an example installation.

[First-time setup](#first-time-setup) · [Home and navigation](#home-and-navigation) · [Tasks and subagents](#tasks-and-subagents) · [Quotas](#quotas) · [Notifications and approvals](#notifications-and-approvals) · [Voice](#voice) · [Display, battery and buttons](#display-battery-and-buttons) · [Bridge settings](#bridge-settings) · [Updates and troubleshooting](#updates-and-troubleshooting)

## First-time setup

1. **Install the firmware.** Back up the board before its first factory flash. The factory image covers saved Wi-Fi and pairing settings. Open the web installer in desktop Chrome or Edge, select your exact board and revision, connect it over USB, and choose **Connect and install**. An already provisioned Pebble can receive updates over Wi-Fi. [Installation and board images](release.md)
2. **Join Wi-Fi.** Close the flashing dialog, leave USB connected, and select **Connect device** under **Set up Wi-Fi**. Enter the network name and password. Leave the bridge address at `auto` for local discovery, or enter its host and port. The page sends these settings over USB and reports the connection result. For a Core2 USB-to-UART board or a browser without Web Serial, use the bridge CLI. [USB and Bluetooth setup](provisioning.md)
3. **Pair with the bridge.** On the Mac or Linux computer running the bridge, enroll the device over USB with `bin/pebble enroll --port <port>` from the bridge directory. Connect the bridge to T3 with a read credential and run the daemon. Once paired and on Wi-Fi, the Pebble can be unplugged. A new pairing has display access by default. [Bridge setup](../bridge/README.md#setup) · [Enrollment commands](../bridge/README.md#commands)

<img src="images/usb-wifi.png" width="520" alt="Web installer with the Waveshare board selected and the USB Wi-Fi form open">

**To change networks later**, hold the clock or host status at the top of round Home for three seconds. On the rectangular display, hold the right half of the Home header. On the **No Wi-Fi** screen, hold anywhere on Home. Hold **Start** on the confirmation sheet, then scan the device's QR code with the ESP BLE Provisioning app or select its advertised name and enter the displayed PIN. The session lasts up to ten minutes. USB setup is also available for an already-flashed board.

| Hold Start to continue. | Scan the code on your own device. |
|---|---|
| <img src="../sim/ref/round466/prov_sheet.png" width="212" alt="Confirm Bluetooth setup"> | <img src="../sim/ref/round466/prov_screen.png" width="212" alt="Example Bluetooth setup QR and countdown"> |

## Home and navigation

Swipe horizontally between **Home**, **Tasks**, and **Quotas**. The dots show your page. On Home, the clock follows the bridge's time zone, the host indicator shows connection status, and the outer rings show provider session usage.

| Home appearance | What it means |
|---|---|
| Pale, slowly breathing pebble | Idle. |
| Blue with orbiting dots | Work is running. |
| Amber pulse and count | Tasks need your attention. Read the summary or open Tasks. |
| Red with flat eyes | A task failed. |
| Green ripple | A task recently finished. |
| Violet accent | A quota limit is affecting work. |
| Sleeping face or scanning arc | The device is offline or looking for its bridge. |

| Work in progress | Attention needed | Recently finished |
|---|---|---|
| <img src="../sim/ref/round466/home_busy.png" width="212" alt="Home with running agents"> | <img src="../sim/ref/round466/home_attention.png" width="212" alt="Amber Home with pending requests"> | <img src="../sim/ref/round466/home_completed.png" width="212" alt="Home after a completion"> |

## Tasks and subagents

When Home says **Tap to open**, tap the round face or the corresponding task row on a rectangular display. **Answer** means a question, **Review** means an approval, and **Sign in** takes place on your computer. You can also open **Tasks** and tap a row. Requests that need you appear first. Detail shows the task's state, elapsed time, progress when reported, and any pending request. A moving progress indicator means the agent is busy without a reported completion fraction.

Scroll down in detail to see subagents. Tap a child for its own progress or request. Tap the background or swipe sideways to go back one level. A “+N not listed” label means the reported child count exceeds the rows available to display. If a parent flags a child's request, open the child to answer it.

| Find a task | Inspect its subagents | Open a child |
|---|---|---|
| <img src="../sim/ref/round466/tasks_attention.png" width="212" alt="Task list with attention items first"> | <img src="../sim/ref/round466/detail_subagents.png" width="212" alt="Task detail with child rows"> | <img src="../sim/ref/round466/detail_subagent_kid.png" width="212" alt="Subagent detail with parent breadcrumb"> |

## Quotas

Swipe to **Quotas** for each provider's reported windows. The number inside a ring is **percent used**. For example, 80% used leaves 20% in that window. The reset countdown tells you when that window renews. Session and longer-term limits can reset at different times. Stale or unavailable readings are labeled. For Codex, the bridge can also read plan limits from the CLI account signed in on the bridge computer. [Codex quota sources](../bridge/README.md#codex-plan-quotas)

| Compare windows | Spot a tight limit |
|---|---|
| <img src="../sim/ref/round466/quotas.png" width="212" alt="Provider quota windows and reset countdowns"> | <img src="../sim/ref/round466/quotas_low.png" width="212" alt="Quota window nearing its limit"> |

## Notifications and approvals

Completion and information cards clear automatically. Attention and error cards stay until dismissed or resolved. When a card says **Tap to open**, tap the card to inspect the task without sending a reply. **Next** skips to the following alert. The number beside it counts the other queued alerts. If you open the task, go back to resume the queue. Pebble skips alerts tied to a request that was resolved or replaced elsewhere. Other cards can be dismissed by tapping outside the choices. The task can still have an outstanding request. Sound cues distinguish completion, attention, and errors. The bridge configuration lets you choose which notification kinds are forwarded. [Notification settings](../bridge/README.md#configuration)

If you see **Reply on your computer**, open the named task in the original app. If you see **Voice reply available**, open the task and tap the upper-right key once or hold the **Hold to speak** control. While a notification covers a task, the hardware key starts a general voice request.

For a supported approval or single-choice question, review the context on the card or in task detail. Hold your choice for **1.2 seconds**, until the ring fills. Releasing early or sliding away cancels the hold. Wait for the result. If the request has changed or expired, check the current task before trying again.

| Read the request | Hold your choice | Check the result |
|---|---|---|
| <img src="../sim/ref/round466/notify_options.png" width="212" alt="Approval card showing the available choices"> | <img src="../sim/ref/round466/respond_hold.png" width="212" alt="Progress ring on a held response"> | <img src="../sim/ref/round466/respond_ok.png" width="212" alt="Successful response confirmation"> |

The bridge needs **device responses** enabled, the device's **Respond** grant, and a separate T3 operate credential for that environment. Supported actions include one-time approval, denial, and up to four choices for a single question. Use T3 for session-wide approvals, multi-select prompts, or a request marked **Respond on your computer**. [Enable device responses](../bridge/README.md#respond-from-the-device)

## Voice

Enable **Local voice** on the bridge, install its speech model, and reconnect the device. Recording and transcription use the microphone on the device and Whisper on the bridge computer. [Voice setup and permissions](../bridge/README.md#voice)

**Press once to speak.** With USB-C facing down, tap the upper-right **PWR** key at 2:30. Wait for the listening screen, speak, then pause for about 0.65 seconds. In a noisy room, press again to finish. Tap the center microphone to cancel. Listening stops after 5.5 seconds without speech or 30 seconds in total.

For hold-to-talk, hold the teal **Hold to speak** control or the lower-right **BOOT** key and release to finish. Slide off the touch control before releasing to cancel.

| What you want to do | Where to start | What happens next |
|---|---|---|
| Ask “What needs me?” or “How much Claude quota is left?” | Press **PWR** on Home. | The bridge answers from its status data. The reply appears on screen and can be spoken aloud. |
| Reply to a thread or answer a pending free-text question | Open the target task, then press **PWR**. | Read the transcript and target. Hold the action for about 0.6 seconds to send it, or cancel. |
| Start a new thread | From Home, say “New task” followed by the prompt. | Review the transcript, select the project, and hold for about 0.6 seconds to confirm. |

| Press once and speak | Review before sending | Choose the project |
|---|---|---|
| <img src="../sim/ref/round466/voice_speak_key.png" width="212" alt="Microphone level and recording timer"> | <img src="../sim/ref/round466/voice_card_reply.png" width="212" alt="Transcribed reply awaiting confirmation"> | <img src="../sim/ref/round466/voice_new_card.png" width="212" alt="New task transcript and project selector"> |

Spoken status works with display access when voice is enabled. Sending text to T3 also requires the device's **Voice** grant and the target environment's operate credential. Quiet hours, muted sound, or zero volume give a text-only status reply.

## Display, battery and buttons

| Waveshare control | When to use it |
|---|---|
| Tap **PWR** | Wake and listen. When voice is unavailable, toggle lock and wake. |
| Tap **BOOT** | Lock or wake the display. Touch, pickup and alerts leave a locked screen dark. |
| Hold **BOOT** while the device is running | Wake or unlock and use hold-to-speak when voice is available. Release to finish recording. |
| Hold **PWR** for about six seconds | Power the board off, including Wi-Fi. Use PWR to start it again. |

**Automatic idle and quiet hours.** With the default desk settings the display dims after five minutes and turns off after thirty. Enable the ambient clock for a dim face with attention, running-task and quota indicators. Its position shifts gradually to reduce burn-in. Touch wakes the ambient face, and pickup can wake an automatically dimmed or sleeping Waveshare. A moon marks quiet hours. Routine completion and info cards stay silent and hidden, while attention and error cards can still appear silently.

**On battery**, firmware caps brightness at 35% and enabled dim/off delays at 20/60 seconds. Shorter delays, lower brightness and disabled timers are respected. Attention can keep a dim display visible. Lock it with a tap on BOOT whenever you want it dark. Plugging in restores the configured profile after the next power reading.

| Ambient clock | Quiet hours | Charging |
|---|---|---|
| <img src="../sim/ref/round466/ambient.png" width="212" alt="Dim ambient clock with activity indicators"> | <img src="../sim/ref/round466/quiet_home.png" width="212" alt="Moon beside the Home clock"> | <img src="../sim/ref/round466/batt_charging.png" width="212" alt="Green charging battery indicator"> |

Home shows battery percentage when the gauge provides it. Amber means below 20%, red below 10%, and a green bolt means charging. The ambient face shows a small low-battery indicator below 15% when running on battery. [Waveshare power controls and experimental light sleep](../firmware/README.md#board-features-ws_amoled_175c)

## Bridge settings

Run `bin/pebble ui` from the built bridge directory to open its local browser settings. **Display and sound** offers Desk, Night, and Battery saver presets, as well as individual brightness, timer, ambient clock, pickup, volume and quiet-hours controls. Changes apply to connected devices. The automatic firmware battery caps also apply when you choose a preset or enter your own values. [Open the settings UI](../bridge/README.md#browser-settings)

<img src="images/bridge-display.png" width="680" alt="Bridge form for display timers, brightness, volume, quiet hours, ambient clock and pickup wake">

| Section | What you can do |
|---|---|
| Overview | Check environment availability, provider quotas and device telemetry. |
| Devices | Label a paired device, grant or withdraw Respond and Voice access, revoke a pairing, or upload matching signed firmware. |
| Environments | Pair another T3 host to see projects from multiple computers. Read and operate credentials are scoped separately per environment. Importing linked T3 environments is experimental. |
| Features | Enable responses or local voice, set up the speech model, manage standalone Claude Code and Codex CLI hooks, and choose the Codex quota source. |
| Logs and crashes | Follow device logs, review crash reports and decode a backtrace with the matching firmware ELF. |

<img src="images/bridge-features.png" width="680" alt="Bridge Features panel showing response and voice controls, standalone adapters, Codex quota source and signing key status">

Standalone hooks let you monitor coding sessions started outside T3. The bridge can run as a background service on macOS or Linux and serve several enrolled devices. [Standalone adapters](adapters.md) · [Multiple environments](../bridge/README.md#multiple-t3-environments) · [Background service](../bridge/README.md#service)

## Updates and troubleshooting

| What you see | What to do |
|---|---|
| **No Wi-Fi** | Check that your 2.4 GHz network is available. To change networks, hold Home for three seconds for Bluetooth setup or use USB. |
| **Connecting** | Wi-Fi is ready. Keep the computer awake while the device opens its secure bridge connection. |
| **Syncing** | The bridge connection is open. If the device keeps waiting for a fresh snapshot, check the bridge logs. |
| **Hosts offline** | The bridge is reachable. Check its connections to your coding environments. |
| **Finding bridge** | Check that the bridge service is running and reachable from the device's Wi-Fi. Configure an explicit bridge address if local discovery is unavailable. |
| **Pair over USB** or **Check pairing** | Check that this bridge still has the device's enrollment. Re-enroll over USB if the pairing was revoked or replaced. |
| **Updating** | Leave the device powered. A signed OTA preserves provisioning. The device reboots and reconnects after accepting the image. An unhealthy update can roll back. |
| **Restart or crash report** | Open the bridge's logs and crash reports. Use the ELF from the exact firmware build to decode the report. |

On round Home, **Live** means the bridge has sent a fresh task snapshot. A quota warning can take the place of the host line. If some environments are down, the host count shows how many are online.

When the connection drops, **Last known** marks the snapshot held in memory. Swipe to Tasks or Quotas to review it. Task timers pause, quota countdowns disappear, and the clock keeps running. Old notification cards close. Voice and approvals stay disabled until a fresh snapshot arrives. Reconnecting needs no tap. The device does not replay a response after a disconnect. If you lost the connection while sending one, check the outcome on your computer.

| Waiting for the bridge | Wireless update | Pairing problem |
|---|---|---|
| <img src="../sim/ref/round466/conn_searching.png" width="212" alt="Device searching for its bridge"> | <img src="../sim/ref/round466/ota_progress.png" width="212" alt="Firmware upload progress on the device"> | <img src="../sim/ref/round466/conn_auth_failed.png" width="212" alt="Device showing an authentication failure"> |

[OTA and recovery](provisioning.md) · [Device logs and crash reports](../bridge/README.md#device-logs-and-crash-reports)

## Other boards and desktop preview

Waveshare's round 466 × 466 display is the physical reference. The M5Stack CoreS3 SE and Core2 ports use a 320 × 240 layout with a persistent header and a smaller task progress ring. These ports are compile-tested. Display, touch and power status are implemented. The Waveshare button, audio and motion controls described above are specific to that board.

| Home | Task detail | Quotas |
|---|---|---|
| <img src="../sim/ref/rect320x240/rect_home_busy.png" width="240" alt="Rectangular Home with status header"> | <img src="../sim/ref/rect320x240/rect_detail_subagents.png" width="240" alt="Rectangular subagent list"> | <img src="../sim/ref/rect320x240/rect_quotas.png" width="240" alt="Rectangular provider quota rings"> |

To explore without hardware, build the desktop simulator and replay a scenario such as `busy.jsonl`. Drag to swipe and click to tap. It runs the same UI and can render individual screenshots. [Simulator instructions and keyboard controls](../sim/README.md)
