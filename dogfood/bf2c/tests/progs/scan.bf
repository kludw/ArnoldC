scan: scan loops move to the nearest zero cell
>+>+>+>+>+                  cells 1 to 5 are 1
[<]                         scan left: stops at the zero in cell 0
>[>]                        scan right from cell 1: stops at the zero in cell 6
++++++++[<++++++>-]<.       cell 5 becomes 49: prints the digit 1
[<]>>>>>>>>                 back to cell 0 and on to cell 8
+>>+>>+>>+                  cells 8 and 10 and 12 and 14 are 1
[<<]                        stride two scan left: stops at the zero in cell 6
++++++++[>++++++++<-]>+.    cell 7 becomes 65: prints A
>[>>>]                      stride three scan right from cell 8: stops at cell 11
++++++++++.                 prints a newline
