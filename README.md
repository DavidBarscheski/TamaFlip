# TamaFlip

Send gift items to a Tamagotchi Paradise from a Flipper Zero.

Version 1.1.0 (see CHANGELOG.md). Unofficial fan project, not affiliated with Bandai.

<p>
  <img src="screenshots/menu.png" alt="Menu" width="45%">
  <img src="screenshots/menu2.png" alt="Menu with the gift count selected" width="45%">
</p>

Left: the menu. Right: the gift count in the header selected, to send several gifts in a row.

Talks to a Tamagotchi Paradise over its 3-prong UART link ("TCP" protocol from
GMMan/tama-para-research, with details confirmed from the disassembled PatchiLab.dll and then
from logs of a real Paradise).

**Status: Ping and Send gift are working on a real Paradise.**

## Wiring (3.3V logic, 460800 8-N-1, no flow control)

| Flipper GPIO        | Paradise prong (left to right: TX, GND, RX) |
|---------------------|---------------------------------------------|
| pin 13 (TX)         | right prong (Paradise RX)                    |
| pin 14 (RX)         | left prong (Paradise TX)                     |
| pin 8 / 11 / 18 GND | middle prong                                 |

Do not connect the Flipper's 3V3 or 5V pins. Avoid clips that scratch the prongs.
This wiring worked on the first real test.

## The secret

Data packets are encrypted with a shared secret that the protocol spec does not publish.
The app reads it from the SD card, it is not compiled in:

    /ext/apps_data/tamaflip/secret.txt

Contents: the ASCII string only, saved as plain ASCII or UTF-8 (a leading BOM, and spaces or
newlines around the text, are ignored). The app checks the file and says so (a gift without a usable secret shows the reason on the result screen):
"Secret OK (N chars)", "Secret file empty", "Secret too long" (over 64 bytes) or
"Secret bad chars/UTF-16?" (anything other than printable ASCII inside, which is what a file saved
by Windows PowerShell's `>` looks like). It never shows the contents.

You have to supply your own secret. It is not published with this project and this repository does not
say where to find it; do not ask for it in issues. Ping works without it, gifts do not.

## Building and running

Install `ufbt` (`py -m pip install --upgrade ufbt`), then in this folder:

    py -m ufbt launch

builds, uploads over USB and starts the app (close qFlipper first, leave the Flipper unlocked on its
main screen). For Unleashed firmware run `py -m ufbt update --index-url=https://up.unleashedflip.com/directory.json` once.

## Using it

The menu has four rows: the gift count (in the header, `x1` to `x99`), category, item and the buttons **Send gift** / **Ping**.

- Up/Down move between rows. Left/Right change the category or item (hold to move faster) or pick a button.
- **Send several gifts in a row:** go up to the header row (`TAMAFLIP x1`) and set the count with Left/Right (hold to
  change by 5). Send gift then runs that many rounds. Each round works like a single gift: on the Tama open
  **Connect > Sent Gift**, press B, and choose **Don't Give**. The app sends the item, pauses 1 s and waits for the
  next round (the header shows `GIFT 3 of 10`). A failed round is retried once, then the run stops. Back stops it
  at any time, and the result screen says how many were sent. The log gets one block per round.
- OK on the item row sends that item; OK on the button row runs the highlighted button.
- While an action runs the screen tells you what to do on the Tama, with a countdown bar for the 60 s waits.
  Back stops it. When it ends a result screen (Gift sent / Didn't work / Cancelled, or "7 of 10 sent" for several gifts) shows; any key closes it.
  A second Back on the menu exits.
- **Hold Up for about two seconds** on the menu (the header says "Keep holding...") turns the screen 180 degrees (for a Flipper mounted upside down in an adapter). The buttons
  follow the screen, and the choice is saved in `/ext/apps_data/tamaflip/settings.txt`. Hold Up again to turn it back.
- The header shows "Key OK" or "No key" depending on whether the secret file loaded.

- **Ping** sends ECHO REQ and waits for ECHO REP (no secret needed). The Paradise answers when it is
  on the **Connect > Download** screen (star icon showing).
- **Send gift**:
  1. Press OK on the Flipper first.
  2. On the Tama open **Connect > Sent Gift** and press B. The app waits up to 60 s for the Tama to start.
  3. The Tama shows its own give menu. Choose the last option, **Don't Give**, which stores the item you
     are sent. The app waits up to 60 s for you to choose; take your time.
  4. The app sends the item, the Tama's reply (item 0 when you chose Don't Give) comes back, and the Flipper
     shows the result. It stays busy for 3 s more, then is free. Back cancels a running operation (a second Back exits).
  Items that do not show up may simply be in the in-game Shop, and some items belong to other models.

The item picker has 7 categories (food, snack, small toy, large toy, planet hat, accessory, glasses) and 385 items.

## If a run times out or fails

Most failures are a bad connection, not the app. Open `log.txt` (see below) and look at the last lines of the failed run:

| What the log shows | What it usually means | What to try |
|---|---|---|
| `Timeout (no reply)` and nothing from the Tama (`<` lines) | No contact at all, or the Tama is not on the Sent Gift screen | Check the 3 prongs sit firmly; reseat the connector; start again |
| `< PKT 2` and one chunk, then silence | The link dropped right after it started | Hold the connector still; reseat it |
| We send `PKT 4` again and again, the Tama answers `ENQ 0` or `CAN` | The Tama hears nothing from the Flipper (the Flipper-to-Tama data line is not touching) | Check the data pin or contact on the Flipper side first, then the Tama's contact |
| A garbled `< ?AK`, then `NAK`, then `CAN` | A byte was corrupted on the wire (loose or dirty contact, too long a wire) | Clean the contacts; keep the wire short and steady |
| `Cancelled (Back pressed)` | You pressed Back | Nothing wrong |

A failed run is harmless: the Tama resyncs and you can simply start again. Mounting the Flipper and the Tama so they
cannot shift (an adapter or clip) helps a lot. Unplugging while a transfer is running is the other common cause.

## Item pictures (optional)

If `/ext/apps_data/tamaflip/icons.bin` exists, the item row and the running screen show a 24x24
black-and-white picture of the item to the left of its name. Without the file the app looks as before.

The pictures are Bandai's artwork, so they are not included. You make the file yourself from your own Paradise:

1. **Dump your Paradise's flash** (a 16 MB backup, read-only). Paramix Studio can do this over a USB-UART link;
   the Flipper's built-in **USB-UART Bridge** app (under GPIO) works for that at 460800 baud. Save it as, for
   example, `tamadump.bin`. Keep this file private too.
2. **Install Python 3 and Pillow:** `pip install pillow`.
3. **Run the script** in this folder (on Windows use `py` instead of `python3`):

       python3 make_icons.py tamadump.bin tama_items.h icons.bin

   It prints how many items got a picture; all 385 should.
4. **Copy `icons.bin`** to `/ext/apps_data/tamaflip/` on the Flipper's SD card with qFlipper, next to `secret.txt`,
   and start the app. The header should still say "Key OK" and the item row shows the picture.

How it works: the script reads the ROM's sprite pack (format from GMMan/tama-para-research), takes each item's
sprite number from its ROM record, crops and shrinks the first frame, keeps dark outlines solid and lightly dithers
the mid tones. It needs the same item table as the app (`tama_items.h`); the app ignores a file made for a different
item count. Keep `icons.bin` to yourself.

## What a real Paradise does (from logs)

All packets are type 2, integers little-endian. The Tama starts the conversation.

1. Tama sends two packets: a 2-byte one (value changes each time) and a 4-byte one holding the number 2
   (its version). The app ACKs both and adopts the session ID from the first chunk.
2. The app waits 2.5 s for a further 4-byte version packet. None comes, so it takes the "we initiate" path:
3. Send our version (int32 1); the Tama ACKs it.
4. Offer our item: send `PKT 2` once and wait. **The Tama only ACKs when the player has chosen on its screen**
   (10-20 s in the logs). Repeating `PKT 2` every 2 s and sending `CAN` while it waited made it reject the data
   afterwards, so the app now sends one `PKT 2`, repeats only every 15 s and never sends `CAN` until the 60 s limit.
5. After the ACK, send the item (uint16). The Tama ACKs the chunk.
6. **Echo check straight away**: the Tama gives us only about 100 ms after that ACK. If it has already started
   its own `PKT 2` the app hands that line to the receive step instead of waiting for an echo reply.
7. The Tama's item (uint16, 0 for Don't Give) arrives and is ACKed.

The code also contains the path PatchiLab uses when the Tama sends the version packet third
(receive Tama's item first, answer its echo, then send ours); the real device has not been seen to use it.

Timeouts and retries match PatchiLab except where noted above: 2 s command, 5 s data, 3 s echo, 3 retries.
Command lines are parsed strictly: `PKT n` and `ENQ n` need a space and plain digits with nothing after them.

## Log file

Every Ping and gift appends to `/ext/apps_data/tamaflip/log.txt`: each line sent (`>`) and received (`<`),
chunk summaries, status messages (`#`), the result, a build date/time header and the item id, with times in
milliseconds. It never contains the secret. The lines are kept in RAM during the action and written when it
ends (an SD write in the middle of the exchange can stall long enough for the Tama to give up), so a run that
loses power mid-action leaves no log. The file starts over once it passes about 64 KB. Copy it off with
qFlipper to share it.

## Item table

`tama_items.h` has 385 items: 235 from PatchiLab.dll (id, category, cost; names corrected against a real ROM dump)
plus 150 taken from a Paradise ROM dump, each in its own category. The 150 have no known cost (0). Fixed items
(Milk, Pellets and similar), one nameless id (6018) and "INFORMATION" are left out.

The table is the union of seven ROM dumps (the original plus Land, Water, Sky, Jade Forest, Tropical and Glacier).
Each edition ships only part of it (239 to 336 items), so the app lists every item but does not know which ones
your Tama accepts. An item from another edition may be refused or not show up. The only ids in the dumps that are
not in the app are internal ones (5001, 5002, 5999, 6000, 6001, 6453, 7998).

How the ROM list was found: the item records are 46 bytes each in three tables, with the item id in the first
16-bit word, a text number in the second and the category in word 11 (1 food, 2 snack, 3 small toy, 4 large toy,
5 hat, 6 glasses, 7 accessory), which matches all 235 PatchiLab items. A ROM can be dumped read-only with
Paramix Studio over a USB-UART link (the Flipper's built-in **USB-UART Bridge** app under GPIO works at 460800).

## Files

- `tcp_proto.c/.h`   portable protocol core (CRC-16, SHA-256, keystream, chunking, PKT/ACK/NAK/ENQ/CAN/ECHO, gift exchange, trace log hook)
- `tama_para.c`      Flipper UI, serial glue, SD secret loading and validation, log file, background worker
- `tama_items.h`     item table (see above)
- `application.fam`  build with `ufbt` from this folder
- `test_host.c`, `test_parse.c`, `ref_vectors.h`   host tests
                     (`cc -pthread -o test_host test_host.c tcp_proto.c && ./test_host`, and
                     `cc -pthread -o test_parse test_parse.c && ./test_parse`)
- `make_icons.py`    builds `icons.bin` (item pictures) from your own ROM dump
- `tools/items.json` raw item table

## Status details

Verified on a real Paradise:
- Ping on the Connect > Download screen at 460800 baud over the wiring above (also via the USB-UART Bridge).
- Send gift end to end, including slow choices of 10-20 s on the Tama, with items from the food, toy and hat/accessory
  id ranges, and at least one item (8124) that PatchiLab's table does not list.
- The encryption, chunk format, CRC and the packet sequence above, from the logs.

Verified on the host:
- CRC-16 and SHA-256 test vectors; chunk bytes match, byte for byte, an independent Python transcription of
  PatchiLab's BuildEncryptedChunk / CryptXor / Crc16IBM
- Send/receive loopback from 0 bytes to multi-chunk, NAK/CAN/abort/wrong-secret handling, strict line parsing,
  the patient PKT wait, the echo-check hand-off and the post-gift wait; clean under ASan/UBSan
- Both gift paths against a simulated Tama written from the same IL (internal consistency only)

NOT verified:
- What the Tama's first 2-byte packet means (the app accepts it without interpreting it).
- Every one of the 150 ROM-only items (untested as gifts, edition-specific items may be refused).
- Gifts that take longer than 60 s to choose.
- Other firmware or other Paradise units: only one Flipper and one Paradise have been tried.

Not implemented on purpose: Download packets (type 0x3) write straight to the device's flash.
Back up the flash first (see Item table) if you ever add them.

## Credits, licence and trademarks

- Protocol notes: GMMan, [tama-para-research](https://github.com/GMMan/tama-para-research) (also the sprite format
  used by `make_icons.py`). Item names and ids were checked against a Paradise ROM dump and the community
  item list.
- PatchiLab (PatchiLab.dll): its gift flow, item table (ids, categories, costs) and packet details were read from
  the disassembled library. None of its code is included. Credit to its author; I could not find a name.
- Paramix Studio by mameise was used as a way to read the ROM and decode item names; none of its code is included.
- The shop codes list on the Tamagotchi Fandom wiki (community-maintained) was used to check item coverage.
- Built for the Flipper Zero with [ufbt](https://github.com/flipperdevices/flipperzero-ufbt); tested on Unleashed
  firmware (unlshd-093).
- Built with help from Claude (Anthropic) as a coding assistant. Tested on real hardware by Dave Barsh.
- Licence: MIT, see LICENSE. It covers this code only, not the Tamagotchi game, its data or artwork.
- Tamagotchi is a trademark of Bandai. This project contains no firmware, ROM data or game graphics: you need
  your own Paradise, your own secret and (for pictures) your own ROM dump.
- Use at your own risk. Sending items writes to your Tama's save; back it up first if it matters.
