ogles2 M9 run 1
===============

What this is
------------
A measurement of where the Raspberry Pi 4's GPU keeps its "tile state"
while it sorts triangles into tiles (ogles2 GitHub issue 7): the library
gave the GPU an address with the enable bit in the wrong place, so the GPU
went on using another program's. Pi 4 card only.

Nothing appears on the screen; it takes a few seconds. Close every other
program that uses the GPU first (ogles2, ogles3, MiniGL, Vulkan): the GPU
is reset twice.

How to run by hand
------------------
1. Open a Shell and type:
       CD <where you copied it>/ogles2-m9-1
       Execute Run-M1
2. Send me the whole results directory.

Contents
--------
Run-M1               the test script
bin/m9_tilestate     the test: RESULT lines are measurements, PASS and
                     FAIL lines check the library
bin/libs/, libs/     the library
notes-template.txt   copied to results/notes.txt at the end
