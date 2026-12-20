; Exporter module for cheri-link-contracts.ll
define i64 @lib_read(ptr "mem.span"="n=c1,esz=16,acc=r,nn,init=0:12,st=proved,org=type" "mem.own"="k=borrow,st=proved,org=type" %p) {
  %v = load i64, ptr %p
  ret i64 %v
}
define void @lib_fill(ptr %p) {
  store i64 1, ptr %p
  ret void
}
define void @lib_consume(ptr "mem.own"="k=consume,fam=malloc,st=proved,org=infer" %p) {
  ret void
}
define "mem.own"="k=own,fam=malloc,uniq,st=proved,org=infer" ptr @lib_new() {
  ret ptr null
}
define void @lib_assumed(ptr "mem.own"="k=borrow,st=assumed,org=src" %p) {
  ret void
}
define void @lib_init(ptr "mem.span"="n=c1,esz=16,acc=r,nn,init=all,st=proved,org=type" %p) {
  ret void
}
define void @lib_esz(ptr "mem.span"="n=c4,esz=4,acc=rw,st=proved,org=type" %p) {
  ret void
}
define void @lib_missing() {
  ret void
}
define i64 @lib_init_prefix(ptr "mem.span"="n=c1,esz=8,acc=r,nn,init=all,st=assumed,org=infer" %p) {
  %v = load i64, ptr %p
  ret i64 %v
}
