# Two-board tests

Two boards, **A** and **B**, are connected through the USB-C cable. Each test runs in both directions (A -> B and B -> A):

- **Y1** HS capture over the cable
- **Y2** HS CDR over the cable
- **Y3** squelch trip at the far end (the cable loss)
- **Y4** termination matrix
- **Y5** FS / LS attach and line state
- **Y6** FS / LS packets
- **Y7** device chirp
- **Y8** long-run soak (run on its own)
- **Y9** Y1 - Y7 in both directions and one [two-board report](reports)

Before the tests, check which adapter belongs to which board with **Identify** on the dashboard: the TX LED LD1 of the named board blinks.

Before a board starts transmitting, the program idles the TX of the other board (TX interlock), so only one board drives the line. The report lists these interlock events.

See also: [Contents](index).
