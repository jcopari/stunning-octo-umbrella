# Lições do Projeto — ft_kernel

- `readelf em locale pt_BR → sempre usar export LC_ALL=C em scripts que fazem parse da saída de ferramentas GNU/LLVM.`
- `Clang freestanding no host → passar -fno-stack-protector junto de -nostdlib para evitar referência indefinida a __stack_chk_fail.`
- `Build incremental sem -MMD -MP → ao alterar layout de struct em kernel/include/*.h, rodar make clean (até -MMD -MP ser adicionado ao Makefile).`
- `Medição eq-perf → nunca rodar run-perf.sh em paralelo com QEMU ou builds pesados (contenção de CPU gera falsos estouros de orçamento).`
- `Branch hints e otimizações → validar contra o caminho de produção do kernel, não apenas contra o harness host (ex.: g_hal != NULL no kernel vs. NULL no host).`
- `Relatório eq-perf → gerar tabelas direto dos JSONs em build/perf/, salvar snapshot para qualquer número intermediário citado e conferir cada atribuição causal contra o git diff antes da revisão.`
- `Margem de arquivo → ao fechar o funcional acima de ~250 linhas, planejar extração modular antes do eq-perf para não comprimir legibilidade no teto de 300L.`
- `Ciclo curto eq-perf → rodar clang-tidy e llvm-objdump -d nos arquivos alterados antes do gate completo; definir critério de parada quando o custo já estiver no piso físico ou dominado pelo harness.`
- `Testes RED (eq-qa) → confirmar que cada asserção falha pelo motivo exato previsto na spec, não apenas que o teste falhou.`
- `QEMU snapshot=on no sandbox → /var/tmp é read-only (ignora TMPDIR); rodar o gate completo com QEMU sequencialmente fora do sandbox ou validar perf determinístico antes.`
