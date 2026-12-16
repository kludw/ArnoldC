cat: copy stdin to stdout byte by byte
The cell is cleared before every read: at the end of the input a read leaves
the cell unchanged so the loop sees a zero and stops (a NUL byte in the input
stops it too)
,[.[-],]
