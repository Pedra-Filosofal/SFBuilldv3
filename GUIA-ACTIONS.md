# SFBuild V3 no GitHub Actions

O workflow foi preparado para a árvore da V3 Alpha 6. A V2 e suas toolchains são independentes deste pacote. O motor e os testes originais da Alpha 6 foram preservados.

## Primeiro uso

1. Para começar do zero, extraia o pacote completo na raiz de um repositório privado. Se a V3 já estiver lá, use apenas o pacote de integração. Preserve a pasta oculta `.github` e mantenha `src`, `dist`, `tools` e `tests` no mesmo nível que ela.
2. Na branch padrão, inclua o arquivo `.github/workflows/sfbuild-v3.yml` e seus auxiliares `tools/coverage_v3.py` e `tests/v3/kernel.c`. Confira se o Git rastreia também `dist/sf_build_v3.h`. Um padrão global de exclusão para `dist/` pode omitir esse arquivo.
3. Com o Actions habilitado e permissão de escrita, abra **Actions → SFBuild V3 → Run workflow**. Escolha a branch e `linux` para testar a suíte e a cobertura primeiro. Use `all` para incluir Windows e macOS. Marque `scale` se quiser exercitar as 1.500 tarefas com 1.024 dependências cada no Linux GCC.
4. Confira o resumo da execução e, em caso de falha, abra o primeiro passo que falhou. A etapa de cobertura imprime os números das linhas sem execução de cada arquivo em `src/`.

O acionamento é manual. Um push sozinho não inicia os testes. O workflow solicita apenas leitura do conteúdo e não persiste credenciais do checkout. Os runners do GitHub recebem o código do repositório selecionado. O workflow não exige tokens pessoais nem publica pacotes.

## O que cada job verifica

| Job | Escopo |
|---|---|
| Linux GCC | Consistência do header, teste do núcleo, suíte da V3, 20 comparações incrementais contra builds GCC limpos e cobertura com gcov |
| Linux Clang | Suíte com ASan, detecção de vazamentos e UBSan. Os programas de referência continuam sendo compilados por GCC |
| macOS Apple Clang | Núcleo, API, pool com transporte simulado, recuperação e certificados em diretórios isolados |
| Windows MSVC x64 | Núcleo, Win32, variáveis de ambiente, substituição de arquivos, compilação, biblioteca e link com cl, lib e link |

O teste adicional do núcleo percorre 32.768 combinações de dois produtos, conclusão, confirmação e estabilidade do contexto. É um teste finito da API C. A verificação com Lean e CBMC da V2, os fuzzers e os testes de SSH em hosts distintos ficam fora deste workflow.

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
