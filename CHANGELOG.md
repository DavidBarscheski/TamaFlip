# Changelog (TamaFlip)

## 1.1.0
- Send the same gift several times in a row: set a count (1 to 99) in the header row of the menu. Each round waits
  for the Tama's Sent Gift, a failed round is retried once, and the result shows how many were sent. Tested on a real
  Paradise (3 gifts in a row).
- Hold Up for about two seconds on the menu to flip the screen 180 degrees; the setting is remembered.
- README: new "If a run times out or fails" section for connection problems.
- README: the item table now notes which ROM editions it was checked against.

## 1.0.0
- Ping and Send gift work on a real Tamagotchi Paradise.
- 385 items in 7 categories; item picker with a menu, a live "what to do on the Tama" screen with a countdown,
  and a result screen.
- Optional item pictures from icons.bin, built from your own ROM dump with make_icons.py.
- Log file on the SD card for troubleshooting (never contains the secret).
- App icon.
