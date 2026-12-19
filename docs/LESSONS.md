# Lições do Projeto — ft_kernel

- `readelf em locale pt_BR → sempre usar export LC_ALL=C em scripts que fazem parse da saída de ferramentas GNU/LLVM.`
- `Clang freestanding no host → passar -fno-stack-protector junto de -nostdlib para evitar referência indefinida a __stack_chk_fail.`
