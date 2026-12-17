Sharing a gameplay replay
=========================

1. Leave **Replay capture** on under **Mods** and reproduce the problem offline.
2. Quit the game normally. Open the diagnostics folder beside @TARGET@.exe.
3. Send the newest file ending in .zip with "replay" in its name. Leave it
   zipped. Mention the stage and roughly when the problem happened.

Each ZIP holds one session, up to about an hour. It includes inputs, checkpoints,
available settings, mod selections and the diagnostic log. Checkpoints may
contain save data. Settings and logs can include local paths. Share privately
with someone you trust. Nothing uploads automatically. Online matches are excluded.

If the game crashes before the ZIP is ready, keep the matching .partial folder
and log. You can zip that folder manually for recovery.

Startup diagnostics
===================

Launch the game normally and reproduce the problem. Diagnostics start before
the launcher opens; no mod or setting needs to be enabled.

For a startup failure, look in the diagnostics folder beside @TARGET@.exe. Each attempt creates a separate timestamped `.log`.
An unhandled Windows crash also creates a matching `.dmp` when possible.
Keep both files from the failing attempt.

If the game folder is read-only, look in
`%LOCALAPPDATA%\NESRecomp\diagnostics` instead. Logs identify the game build,
Windows version, CPU and display adapters, startup phase, renderer/audio setup,
enabled mods, and exception details. Files stay on your computer; nothing
uploads automatically. Logs and crash dumps can contain local paths or process
memory; review them before sharing.

If Windows prevents the executable from starting at all, run
`Collect-Diagnostics.cmd` from the extracted folder, reproduce the problem,
and send the `diagnostics` folder it reports. This helper also records loader
failures that happen before the executable can write its own log.
