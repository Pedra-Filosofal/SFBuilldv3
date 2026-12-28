# SFBuild V3 no GitHub Actions

O [workflow SFBuild V3](.github/workflows/sfbuild-v3.yml) roda em pushes na `main` e em pull requests destinados a ela. Cada execução automática inclui os sete jobs abaixo. Uma falha em um compilador não cancela os outros. Uma atualização da mesma branch ou do mesmo pull request cancela a execução anterior daquele evento.

## Execução manual

Em [Actions → SFBuild V3](https://github.com/Pedra-Filosofal/SFBuilldv3/actions/workflows/sfbuild-v3.yml), clique em **Run workflow**, selecione a branch e escolha `all`, `linux`, `windows`, `macos` ou `formal`. A opção `linux` inclui as verificações formais. A opção `formal` executa somente Lean, CBMC e o teste C do núcleo.

A opção `scale` adiciona 1.500 tarefas com 1.024 dependências cada ao job de cobertura em Linux x64. Para usá-la, escolha `linux` ou `all`. O teste de escala fica desligado nas execuções automáticas.

## O que cada job verifica

| Ambiente | Testes |
|---|---|
| Ubuntu 24.04 x64 com GCC | Núcleo, suíte completa, 20 rodadas do oráculo incremental e cobertura por módulo com gcov |
| Ubuntu 24.04 x64 com Clang | Núcleo e suíte com ASan, detecção de vazamentos, UBSan e 12 rodadas do oráculo |
| Ubuntu 24.04 ARM64 com GCC | Núcleo, suíte nativa e 12 rodadas do oráculo |
| Ubuntu 24.04 x64 com Lean e CBMC | [Contratos e equivalência Lean/C](tests/formal/README.md), builds em diretórios independentes, verificação simbólica do núcleo, distribuição e campos binários, além do teste C independente. O resumo mostra os limites e os casos por família |
| macOS 15 ARM64 com Apple Clang | Núcleo, API, pool com transporte simulado, recuperação e certificados |
| Windows Server 2025 x64 com MSVC | Núcleo, Win32, compilação, biblioteca estática, link, reuso e limpeza com `cl`, `lib` e `link` |
| Windows Server 2025 x64 com clang-cl | Mesmos testes com `clang-cl`, `llvm-lib` e `lld-link` |

Todos os jobs conferem a consistência de `dist/sf_build_v3.h` com `src/`. O teste C do núcleo percorre 32.768 combinações. O oráculo compara os produtos incrementais com builds limpos em GCC. O resumo da execução mostra a cobertura e o log do gcov lista as linhas sem execução.

O workflow usa `contents: read` e o checkout não persiste credenciais. O job formal baixa Lean 4.37.1 e CBMC 6.11.0 para Linux e confere o SHA-256 dos arquivos antes da extração, inclusive quando os recupera do cache. A pasta local `toolchains/` não é enviada ao GitHub.

## Reprodução local em Linux

Com Python 3.9+, GCC e gcov da mesma instalação, GNU ar, Bash e os utilitários POSIX da suíte, rode os comandos na raiz da V3.

```bash
python3 tools/amalgamate.py --check
tmp="$(mktemp -d)"
gcc -std=c11 -Wall -Wextra -Werror -Idist tests/v3/kernel.c -o "$tmp/kernel"
"$tmp/kernel"
python3 tools/coverage_v3.py --rounds 20 --scale
```

O relatório soma a união de linhas e funções instrumentadas do header em todos os executáveis testados pela suíte. O mesmo trecho presente em vários executáveis conta uma vez. Os números são mapeados para os módulos originais por meio das seções do header gerado. A métrica não inclui cobertura de ramos, código excluído pelo pré-processador nem o teste adicional do núcleo executado separadamente.

A suíte com Clang requer o runtime de sanitização e um ambiente que permita a execução do LeakSanitizer.

```bash
CC=clang ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 python3 tests/run.py --sanitize --rounds 12
```

Se o header estiver desatualizado, execute `python3 tools/amalgamate.py` e confira o diff antes de versionar. Mantenha o header gerado com finais de linha LF. O pacote completo inclui uma regra de Git para isso.

[Documentação do GitHub sobre execução manual](https://docs.github.com/en/actions/how-tos/manage-workflow-runs/manually-run-a-workflow)
