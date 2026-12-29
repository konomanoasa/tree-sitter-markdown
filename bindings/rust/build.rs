fn main() {
  let mut build = cc::Build::new();
  build.std("c17");
  if build.get_compiler().is_like_msvc() {
    build.flag("-utf-8");
  }

  println!("cargo::rerun-if-changed=src");
  let library = std::env::var("CARGO_MANIFEST_LINKS").unwrap();
  build
    .files(["src/parser.c", "src/scanner.c"])
    .compile(&library);
}
