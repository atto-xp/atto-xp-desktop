; Independently authored LLVM IR linked to desktop C counter.
; Not emitted from the AttoLang compiler.
declare i32 @axp_desktop_counter_42_v1()
define i32 @main() {
entry:
  %v = call i32 @axp_desktop_counter_42_v1()
  ret i32 %v
}
