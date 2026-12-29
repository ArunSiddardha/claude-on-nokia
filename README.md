# Claude on a Nokia 2660 Flip

Hold the green call button, ask something, let go. Claude answers out loud from the phone's own speaker. The small outside screen can also turn yellow when a Claude session needs you, once you connect your own sessions (see below).

Claude does not run on the phone. Claude Code runs on a Mac, and the phone is the screen, the keys and the speaker, over a USB cable. The app is loaded into the phone's memory only. Pull the cable, restart the phone and it is a normal Nokia again.

Video: https://youtu.be/4hREqIuIBCc

## Before you try it

- The working project was tested on one phone, a Nokia 2660 Flip TA-1480, with one Mac (Apple silicon). Other versions of the 2660 may use different parts.
- The phone app here is the same build we tested and used in the video. The Mac code was tidied up for sharing after that, so open an issue if something doesn't work.
- Use only a phone you own, and one you can afford to lose. This is at your own risk.
- These scripts never write to the phone's storage. The tools they use can, so don't run other `spd_dump` commands unless you know what they do.
- Calls and texts don't work while the app is running.

## What you need

- macOS with [Homebrew](https://brew.sh)
- Claude Code, installed and signed in (`claude` works in your terminal)
- A USB cable that carries data

```sh
brew install libusb sox ffmpeg whisper-cpp arm-none-eabi-gcc
python3 -m venv .venv
.venv/bin/pip install pillow
./setup.sh
```

`setup.sh` downloads two public tools at fixed versions and a small loader file, adds the phone app and builds it. It doesn't touch a phone.

Speech to text needs a Whisper model:

```sh
mkdir -p ~/.local/share/whisper
curl -L -o ~/.local/share/whisper/ggml-large-v3-turbo.bin \
  https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-large-v3-turbo.bin
```

You also need two small files that describe your phone's keys and pins, `keymap.bin` and `pinmap.bin`. Put them in `workdir/`. The [fpdoom guide](https://github.com/ilyakurdyukov/fpdoom/blob/main/sdboot_t117/README.md) explains how to get them from your phone's firmware. They are not included here.

## Run it

1. Turn the phone off and unplug it.
2. Start the link. It waits ten minutes for the phone.

   ```sh
   .venv/bin/python mac/flipd.py --link 600
   ```

3. Hold the `*` key and plug the phone in. Let go when the terminal says `app loaded`. If nothing happens, take the battery out, hold `*`, plug in, then put the battery back.
4. In a second terminal, start the screens and keys:

   ```sh
   .venv/bin/python mac/flipd.py --ui
   ```

macOS asks for microphone access the first time.

To see the screens without a phone:

```sh
mkdir -p preview && .venv/bin/python mac/flipd.py --preview preview
```

## Show your own sessions and jobs

Copy `status.example.json` to `workdir/status.json` and have your own scripts update it. A session with `"state": "waiting"` and an `updated` time in the last hour turns the outside screen yellow.

What is in that file is sent to Claude along with your question, so leave out anything you don't want sent.

## Settings

`mac/flip.json`

| Setting | What it does |
| --- | --- |
| `mic` | `mac` uses the Mac's microphone, `nokia` uses the phone's |
| `mac_mic` | `default`, or the name of a microphone |
| `speaker` | `nokia` or `mac` |
| `voice` | Any voice listed by `say -v '?'` |
| `words` | Names you say often, so they are heard correctly |
| `claude_model` | The model Claude Code should use |
| `whisper_model` | Where the Whisper model is |

To save a voice note, press 1 on the home screen, then hold green and speak. Notes are saved as text in `notes/` on your Mac.

Recordings of your voice are deleted after they are turned into text on your Mac. The text of a question is sent to Claude. The last screens and the last spoken answer stay in `workdir/` until they are replaced.

## What is in here

- `mac/flipd.py` draws both screens and handles the keys
- `mac/talk.py` records, turns speech into text, asks Claude and speaks the answer
- `phone/flip/` is the app that runs on the phone
- `phone/fpdoom.patch` is what we changed in fpdoom

## Credits

This only works because other people did the hard part first.

- [ilyakurdyukov](https://github.com/ilyakurdyukov) wrote [spreadtrum_flash](https://github.com/ilyakurdyukov/spreadtrum_flash) and [fpdoom](https://github.com/ilyakurdyukov/fpdoom)
- BrownCoatJustice tested and wrote down how to connect to this phone in [spreadtrum_flash issue 44](https://github.com/ilyakurdyukov/spreadtrum_flash/issues/44)
- theaperturecat got fpdoom running on a Nokia 2660 (TA-1474) with the author in [fpdoom issue 26](https://github.com/ilyakurdyukov/fpdoom/issues/26)
- [maxmaster55](https://github.com/maxmaster55/ums9117-linux) wrote the Linux audio driver that `phone/flip/sound.c` follows

## Licence

GPL-2.0-only, because the sound code follows a GPL-2.0-only driver. fpdoom itself is public domain, see `phone/fpdoom-LICENSE.txt`.

Not connected to Nokia, HMD or Anthropic.
