# Sound Desk

A lightweight Windows 11 audio player for opening tracks quickly. Click the stereo waveform to seek, switch to a live spectrum, or press Space to play and pause. Sound Desk plays common audio formats and the audio from video files such as MP4.

**[Download the latest release](https://github.com/serhii-rieznik/sound-desk/releases/latest)** for Windows 11 x64. Extract the ZIP and double-click **Start Sound Desk.cmd**.

The app ZIP is about **5 MB**. If your PC needs the Windows App Runtime, setup downloads it from Microsoft once, about **116 MB**. After that, you can open `SoundDesk.exe` directly from the `SoundDesk` folder.

![Stereo waveform with separate left and right channels and a playback marker](docs/images/waveform.png)

## Seeking on a 15-minute MP3

| Measurement | Before optimization | With the seek index |
| --- | ---: | ---: |
| Time from seek to playback | 29.5 ms | **17.3 ms** |
| Audio file data read | 19.6 MiB | **128 KiB** |

Median of nine warm runs at the 95% position on the same MP3 and PC. The seek index is available after waveform analysis finishes.

![Live spectrum with frequency and decibel scales](docs/images/spectrum.png)
