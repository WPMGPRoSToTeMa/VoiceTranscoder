# Changelog

## 2017RC7

For Linux servers. To update, stop the server, replace `addons/VoiceTranscoder/VoiceTranscoder.so` and start it again. The settings in `VoiceTranscoder.cfg` have not changed.

### Fixed

- A sound file that is not a WAV file froze the server when a plugin played it, for example with `VTC_PlaySound` of ReAPI. So did some WAV files that were in order. A file that cannot be played is skipped now, and the server log says why.
- A sound with an uncommon sample rate, for example 11111 Hz, made the module write past the end of its sample buffers, which could crash the server.

### Changed

- Sounds are played from WAV files with PCM of 8 or 16 bits at 8000 to 192000 Hz. A file in another format, for example with 24 bits, was played as noise before. Now it is skipped with a line in the server log.

## 2017RC6

For Linux servers. To update, stop the server, replace `addons/VoiceTranscoder/VoiceTranscoder.so` and start it again. The settings in `VoiceTranscoder.cfg` have not changed.

### Fixed

- A damaged voice packet could crash the server.
- Speech was lost after a pause: after one second of silence the listeners missed the next 840 ms.
- A voice packet that the module could not read dropped its sender from the server. Now only the packet is skipped and the player stays, so a change of Steam's voice format does not empty the server.
- A loud microphone of a client with the old codec crackled for clients with the new one.
- Two clients with the old codec that talked at the same time spoiled each other's voice for clients with the new codec, because both had the same SteamID.
- On ReHLDS clients were told an empty codec name after the right one.
- `sv_voicequality` outside of 1 to 5 crashed the server or left the clients with the old codec without voice, and a change during a map silenced those of them who were already playing. It is kept within 1 to 5 now and stays the same for a whole map. To change it, edit `VoiceTranscoder.cfg`, which is read at the start of every map.

### Added

- `VTC_Status` in the server console or over rcon: the codec and the voice format of every player, and how many of their packets were heard, skipped (with the last reason) and over the limit of `VTC_MaxDelta`.
