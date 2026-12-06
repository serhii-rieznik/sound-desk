# Sound Desk

A lightweight Windows 11 audio player for opening tracks quickly. Click the stereo waveform to seek, switch to a live spectrum, or press Space to play and pause. Sound Desk plays common audio formats and the audio from video files such as MP4.

**[Download SoundDesk.exe](https://github.com/serhii-rieznik/sound-desk/releases/latest/download/SoundDesk.exe)** for Windows 11 x64 and double-click it.

The **27.5 MB** download includes the Windows App Runtime. On first launch it unpacks the files to `%LOCALAPPDATA%\Sound Desk` and reuses them on later launches.

![Stereo waveform with separate left and right channels and a playback marker](docs/images/waveform.png)

## Seeking on a 15-minute MP3

| Measurement | Before optimization | With the seek index |
| --- | ---: | ---: |
| Time from seek to playback | 29.5 ms | **17.3 ms** |
| Audio file data read | 19.6 MiB | **128 KiB** |

Median of nine warm runs at the 95% position on the same MP3 and PC. The seek index is available after waveform analysis finishes.

![Live spectrum with frequency and decibel scales](docs/images/spectrum.png)
