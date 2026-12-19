//===-- AVMCallingConv.td - AVM calling conventions ---------*- tablegen -*-===//

// AVM's no-split, close-on-first-stack-argument allocator is implemented in
// AVMCallLowering.cpp. It cannot be expressed faithfully as a declarative
// sequence of independent TableGen assignments.
