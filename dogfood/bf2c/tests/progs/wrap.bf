wrap: cell values wrap around modulo 256
-.                       zero minus one is 255: prints the byte 255
++.                      255 plus two wraps to 1: prints the byte 1
---                      1 minus three wraps to 254
[--->+<]                 subtract three until zero; cell 1 counts the rounds
>.                       254 needs 170 rounds of minus three: prints the byte 170
[-]+                     a clear loop then cell 1 is 1
[---]                    from 1 a clear loop of odd steps still reaches zero
++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++
++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++
++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++
++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++
                         256 increments are zero again
+++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++
.                        and 65 more: prints A
>+[+>+<]>.               count up from 1 to 256 in cell 2 while cell 3 counts the 255 rounds: prints the byte 255
>----------.             10 below zero is 246: prints the byte 246
