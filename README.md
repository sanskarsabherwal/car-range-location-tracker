# Smart OBD-II Range and Tracking System for Older Cars

Team Ghost Riders, CSCE 438.

## Notes for the MS3 paper

- Remove bug #4 (no DE9 connector on the BOM): the SparkFun DE9 breakout (BOB-29195) is ordered.
- Remove bug #5 (no fuse on the 12V input): OBD-II pin 16 is already fused by the car, the
  same reason OBD-II scanners carry no fuse of their own.
