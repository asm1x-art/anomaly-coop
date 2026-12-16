# Static analysis round 2: xrNetServer, luabind, lua-extensions (2026-12-16)

clang-tidy 22: xrNetServer 8 files; luabind 20 and lua-extensions 3 files with their own headers included
(`SA_HF`/`SA_XHF` in run.sh). Nothing fixed: every report is debug-only, MP-only or a false positive.

| Where | Check | Verdict | Notes |
|---|---|---|---|
| xrNetServer/NET_Client.cpp:1167 (Sync_Average) | DivideZero | theoretical | Averages clock-sync samples; called only after samples were collected (MP sync). |
| xrNetServer/NET_Common.cpp:174, :180, :220 | unix.Stream | debug-only | `-dump_traffic` writes raw packets; `fopen` result unchecked. Only with that key. |
| xrNetServer/NET_Compressor.cpp:411, :423 | NullDereference | debug-only | Compression statistics (`g_net_compressor_gather_stats`) entry may be null; stats are off by default. |
| luabind/class.hpp:675, :677, :685; luabind/scope.hpp:92, :94, :104 | use-after-move | false positive | Move constructor/assignment idiom: the base part is moved, the derived member is read afterwards on purpose. |
| luabind/src/class_rep.cpp:1515 | NullPointerArithm | harmless | `nullptr + offset` for a null object; the result is never dereferenced for null. |
| luabind/src/class_rep.cpp:1569 | move-const-arg | harmless | `std::move` of a const: a copy. |
| lua-extensions/script_additional_libs.cpp:200 | random-generator-seed | intended | Lua `math` helper generator, seeded later by scripts. |
