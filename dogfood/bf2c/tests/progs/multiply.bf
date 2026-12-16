multiply: multiply and copy loops (the optimiser turns them into straight code)
++++++[>+++++++<-]>.        6 times 7 is 42: prints an asterisk
[->+>+<<]>.>.               copy 42 into cells 2 and 3 and print both
[-<<+>>]<<.                 move cell 3 back into cell 1: prints an asterisk
>[-<+++>]<.                 cell 2 times 3 added to cell 1 is 168: prints the byte 168
>+++++[<+++++>+]<.          a loop counting up from 5 to 256 adds 5 times 251 to cell 1
                            168 plus 1255 is 143 modulo 256: prints the byte 143
>>++++++++++[>++++++++++<-]>[->+>++>+++<<<]>>>.<.<.
                            100 copied with the factors 1 2 3: prints 44 then 200 then 100
>>>>+++++++++++++[->>----<<]>>.
                            from cell 5 on to cell 9: 13 times minus 4 is minus 52
                            which is 204 in cell 11: prints the byte 204
[-]++++++++++.              a newline
