oob_mult: a multiply loop whose body reaches left of cell 0 when it runs
[-<+>]        cell 0 is zero: the loop does not run and nothing is checked
+++           cell 0 is 3
>>+++[->+>>++<<<]   fine: cells 3 and 5 get 3 and 6
<[-<+>>>+<<]   cell 1 is zero: not run
<[->>+<<<<+>>]  runs: the second move of its body leaves the tape
