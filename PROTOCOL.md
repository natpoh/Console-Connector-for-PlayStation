# Where the protocol comes from

Sony has published no description of Remote Play's protocol. This says where each part of what the
program knows was learnt, and what is only a guess. The numbers are those the code refers to.

## How it was written

In two sides, so that no code of another client gets into this one:

- **The describing side** read the source of chiaki-ng (AGPL-3.0, commit 43728af2) and wrote down in
  prose, in its own words, how the consoles speak. It wrote no code for this program.
- **The writing side** wrote all the code here from that description and the sources below. It has never
  opened the code of chiaki or of a client made from it. Questions were answered by correcting the
  description, not by quoting code.

Both sides were separate sessions of an AI assistant (Claude), led by natpoh. The description is
not part of this repository.

## The fixed values

`keys/fixed_keys.txt` holds 262 rows of 16 bytes and the client's name: values and no code, in a file of
their own. They are part of Sony's program, and came to us as plain values out of chiaki-ng, through the
describing side. They are not ours, and the MIT licence does not cover them; see `keys/README.md`.
Without them the program still finds and wakes consoles, and can do no more.

## Other sources

- **[2018]** `ps4-remote-play` by Pierre Bourdon, Apache License 2.0, read in the copy
  `kingcreek/ps4-remote-play`, commit b7dec18ef4: the pairing of older PS4 systems, its cipher, the wake
  message.
- **[waker]** `ps4-waker` by Daniel Leong, MIT License: how a console is asked who is there.
- **[SDL]** `SDL_hidapi_ps4.c` and `SDL_hidapi_ps5.c`, zlib License: how a DualShock 4 and a DualSense say
  what they feel.
- **[seen]** Our own observation: what a client known to work, run from outside, said to our stand-in console
  on the same PC, with a made-up number and account.
- **[paper]** "Are Remote Play Streaming Systems Doomed to Fail?", IEEE MultiMedia 2021: UDP both ways, H.264.

"The description" is the one above.

## The parts

**0. Versions** (`dialect.cpp`). A PS4 on 8.0 or newer speaks 10.0, one on 7.x speaks 9.0, a PS5 1.0: the
description. Of these, only 10.0 has met a real console.

**2. Finding** (`discovery.cpp`). [waker], the description. The question ends with a zero byte.

**3. Waking** (`discovery.cpp`). [2018], the description; equal to [seen] byte for byte.

**4. Pairing** (`pairing.cpp`, `http.cpp`). The description; for 7.x also [2018], and where both speak of the same
constants they agree. A PS4 below 7.0 is refused: it wants the PSN name, which is not asked for.

**5. Asking for a session** (`control.cpp`). The description. Another version is tried once each. The first request is
tried again for up to 15 s, since a console says that it is on before it listens (our guess).

**6. The control connection** (`control.cpp`, `port_cipher.cpp`). The description. No session id is an error; none is
made up.

**7. Transport and link test** (`talk.cpp`, `link_test.cpp`). The description; the form of the link test's
opening was first [seen].
- A size request counts only once it is confirmed: one that is lost holds up those after it.
- After the keys are made, a chunk from before them that comes again is confirmed again.
- One word of the network that nobody listens there, or one message that is not confirmed, does not
  end a game in which the console is still heard: the first is passed over, the second given 20 s (our
  guess). In silence it gives up after 5 s.

**8. Opening and leaving the stream** (`stream.cpp`, `session.cpp`). The description. H.264 only, on a PS5 too. A
console whose key is not signed as described is refused. To leave: a goodbye, the stream closed, then the
control connection; the goodbye's confirmation is waited for half a second. How long a console says "in use"
(80108b10) afterwards is not known. A PS4 on 14.05 said so 6 s after a stop and no more after 12 s, so a
new session asks again for 20 s.

**9. Keys** (`stream_keys.cpp`). The description; the curve secp256k1 and the ciphers are OpenSSL's, the GCM check
value with a vector of 16 bytes is worked out after NIST SP 800-38D.

**10. Picture and sound** (`pictures.cpp`, `sounds.h`). The description. A picture is given up once a later one has
waited 16 ms for it. For a sound packet that never came, the decoder fills in.

**11. Repair, and what cannot be repaired** (`repair.cpp`, `stream.cpp`). The description. After a loss beyond repair nothing is
shown until a picture comes that stands on its own.

**12. The gamepad** (`pad_out.cpp`, `ps_pad.cpp`, `hid.cpp`). The description for what the console is told, [SDL] for
what the pads say. It calls itself a DualShock 4, to a PS5 too ([seen]). The signs of the motion's axes, and
where forward is at the start, are our guess.

## What is not known

- how a real console takes motion, the touchpad, 1080 lines and other bit rates from this program
- how patient it is, and how it answers when it is asked for a fresh picture
- how many repair units it sends, and how often a loss on Wi-Fi is more than they mend
- everything about a real PS5
