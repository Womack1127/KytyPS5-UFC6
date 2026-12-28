# RX 580 test files (issue #43)

`rx580-test.zip` holds three changed copies of one program of the game, for trying on
[v1.3.7-test4](https://github.com/Womack1127/KytyPS5-UFC6/releases/tag/v1.3.7-test4) with an RX 400 / RX 500 card
that shows only a thin diagonal line. The steps are in
[issue #43](https://github.com/Womack1127/KytyPS5-UFC6/issues/43).

Each copy draws the same picture as the original; only the way the pixel position is handed to the
graphics card differs. `make_rx580_test.py` is the script that made them from the player's dump.

This branch is only a place to download the test files from. It is not part of any release.

## Second set (28 Dec): the thin lines in fights

`rx580-lines-test.zip` holds three more copies of the same program (the last step of the frame), made by
`make_rx580_lines_test.py` from the copy that brought the picture back:

- `rx580-4`: no film grain pattern and no dither pattern
- `rx580-5`: writes the scene as it arrives at this step, nothing added
- `rx580-6`: no film grain pattern only

The steps are in issue #43.
