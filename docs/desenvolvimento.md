# Desenvolvimento

Execute os comandos na raiz do repositório com Python 3.9 ou superior. No Windows, use `python`. Em Linux e macOS, substitua por `python3`. Os scripts usam a biblioteca padrão do Python.

## Ciclo local

Edite os módulos em [src/](../src/). [amalgamate.py](../tools/amalgamate.py) gera o arquivo de distribuição [sf_build_v3.h](../dist/sf_build_v3.h) com finais de linha LF. Versione esse arquivo junto com as mudanças de código. Os testes conferem se ele está atualizado antes de compilar.

```sh
python tools/amalgamate.py
python tools/check.py
```

| Comando | O que executa |
|---|---|
| `python tools/amalgamate.py --check` | Compara o header com os módulos sem escrever arquivos |
| `python tools/check.py kernel` | Verifica o header e as 32.768 combinações do núcleo em C |
| `python tools/check.py native` | Inclui o núcleo e os testes da plataforma. É o padrão |
| `python tools/check.py formal` | Inclui o núcleo e a [verificação Lean, C e CBMC](../tests/formal/README.md) |
| `python tools/check.py all` | Combina as suítes nativa e formal da máquina atual |

As suítes usam diretórios temporários. Os programas em [tests/integration/](../tests/integration/) criam e removem arquivos relativos ao diretório de trabalho. Use o executor para mantê-los isolados.

### Testes por plataforma

A suíte nativa inclui [o teste de arena](../tests/integration/arena.c) e [o fluxo da CLI](../tests/cli_ux.py). Este cria um projeto temporário, verifica a proteção dos arquivos do usuário e exercita a atualização da receita com sucesso e com falha. Para reproduzir só esse fluxo, rode `python tests/cli_ux.py gcc`.

- **Windows** usa GCC/MinGW por padrão. Testa Win32, o exemplo `hello` e os adaptadores encontrados no PATH. Para exigir um driver específico, execute `python tools/check.py native --cc cl` ou `python tools/check.py native --cc clang-cl` em um terminal x64 com o SDK do Windows e os headers do Visual Studio configurados.
- **Linux** requer GCC, GNU ar, Bash e utilitários POSIX. A suíte [tests/run.py](../tests/run.py) compila os testes de integração, simula kqueue e compara builds incrementais com builds limpos. Para os testes opcionais em [tests/platform/](../tests/platform/), `clang_cl.py` usa Zig e `ssh_loopback.py` requer OpenSSH local.
- **macOS** usa Apple Clang para o núcleo, a API, os workers simulados e os certificados.

### Lean e CBMC

A suíte formal precisa de GCC, Lean 4.37.1 com Lake e CBMC 6.11.0. Para preparar as ferramentas em Windows x64 ou Ubuntu 24.04 x64, execute uma vez o primeiro comando abaixo. O segundo confere uma instalação existente sem fazer downloads.

```sh
python tools/toolchains.py
python tools/toolchains.py --check
python tools/check.py formal
```

O [instalador](../tools/toolchains.py) usa `curl`, confere o SHA-256 dos pacotes oficiais e extrai as ferramentas em `toolchains/`. Ele usa Windows Installer em modo de extração no Windows e `tar`, `zstd` e `dpkg-deb` no Ubuntu. Os arquivos de instalação ficam em `.downloads/`. Ambas as pastas ficam fora do Git.

Para usar ferramentas já instaladas, mantenha os executáveis no PATH ou defina `SFBUILD_TOOLS` com o caminho da pasta de toolchains portáteis. Os comandos de teste priorizam os binários locais e preservam o ambiente do terminal. Nenhum teste inicia downloads.

### Cobertura e sanitizadores no Linux

Use GCC e gcov da mesma instalação. A cobertura agrega linhas e funções do header por módulo de origem, contando cada trecho uma vez. A medição exclui o teste isolado do núcleo, os ramos e o código excluído pelo pré-processador.

```sh
python3 tools/coverage.py --rounds 20
CC=clang ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 python3 tests/run.py --sanitize --rounds 12
```

Acrescente `--scale` ao comando de cobertura para testar 1.500 tarefas com 1.024 dependências cada.

### Fuzzing estrutural

Use Python 3.9+ e Clang com os runtimes de libFuzzer, ASan e UBSan. No Linux, a execução também habilita a detecção de vazamentos. No Windows x64, use LLVM-MinGW com o diretório `bin` no `PATH`. O driver MinGW exige ligar o runtime do libFuzzer explicitamente, o que o script faz ao compilar.

```sh
python tests/fuzz/run.py --runs 0
python tests/fuzz/run.py --runs 5000 --seed 31
python tests/fuzz/run.py --target msvc --runs 50000 --seed 73 --keep-corpus
python tests/fuzz/run.py --target msvc --replay .tmp-fuzz/msvc/crash-EXEMPLO
```

Cada formato roda em um processo separado. `--runs 0` verifica somente os casos de aceitação e rejeição em [seeds.py](../tests/fuzz/seeds.py). Um valor positivo acrescenta o orçamento do libFuzzer **por formato**, incluindo a leitura do corpus. Use `--target` para selecionar um leitor.

| Alvo | O que a suíte verifica |
|---|---|
| `gnu` | Regra de dependências, escapes, continuações e tamanho dos nomes |
| `msvc` | JSON de dependências, versão, fonte, UTF-8, escapes Unicode e campos duplicados |
| `history`, `certificate` | Dicionário, referências, versões, campos provisórios e detalhes opcionais. Após uma leitura válida, a suíte grava e relê os registros e confere as evidências |
| `hint`, `manifest`, `tree` | Listas de dependências, manifesto de ação e inventário de árvore do cache compartilhado |

O [teste em C](../tests/fuzz/parsers.c) chama os leitores do header em um diretório temporário. Nenhum comando ou caminho extraído das amostras é executado ou aberto. Nos formatos binários, cada amostra contém o corpo do registro. O teste calcula o checksum antes da leitura e verifica separadamente a rejeição de checksums alterados. O limite por entrada é 128 KiB.

O libFuzzer salva entradas que provocam falhas em `.tmp-fuzz/<alvo>/`. Use `--replay` com o arquivo original, no mesmo sistema e com a mesma toolchain. Para continuar uma campanha, use `--keep-corpus` em cada execução. `--output` substitui a pasta base. Uma falha nos casos fixos identifica o alvo, o grupo e o índice em `seeds.py`. A semente sozinha não garante a mesma sequência entre versões do compilador.

### Fuzzing incremental, concorrência e recuperação

O [executor](../tests/stress/run.py) compila o header em um driver de testes e cria um workspace temporário por cenário. Use Python 3.9+ com GCC ou Clang. No Windows, também é possível escolher `--cc cl` ou `--cc clang-cl` em um terminal com o SDK configurado.

```sh
python tests/stress/run.py
python tests/stress/run.py --suite diff --seed 73 --rounds 120
python tests/stress/run.py --suite concurrent
python tests/stress/run.py --suite faults
python tests/stress/run.py --baseline --seed 31 --rounds 48
python tests/stress/run.py --cc clang --sanitize
```

**Incremental.** A cada rodada, o teste compara os bytes dos produtos com uma compilação limpa e um modelo independente em Python. Cada bloco de doze edições embaralha mudanças de entrada, troca de header descoberto, alteração de argumento e aresta, remoção e dano de produtos, edição com horário restaurado, reversão e ausência de mudanças. O teste confere o subconjunto pedido antes de completar o grafo, alterna cache e paralelismo, intercala `--fast` com o modo normal e exige reuso ao repetir a operação. Para reproduzir, repita a semente e use como `--rounds` o número da rodada que falhou. O padrão é `balanced` (7,3). `--baseline` seleciona (0,0).

**Concorrência.** Os workers sinalizam quando os temporários estão prontos e aguardam a liberação pelo teste. O executor verifica quatro processos no mesmo estado, três publicadores de cache em workspaces independentes e uma edição entre a leitura e a publicação. Nesse último cenário, o modo normal deve recusar o resultado e restaurar a versão anterior. O modo rápido pode publicar provisoriamente e a próxima execução normal deve corrigir o produto.

**Falhas.** O [driver de testes](../tests/stress/faults.h) conta as chamadas de um `verify` com dois passes. Repete o caso com uma falha por vez nas leituras, escritas, fechamento de streams de saída, substituições, criação e espera de processos. Também injeta cancelamento após o término de tarefas e a aceitação de cada passe. Para cada posição verifica o histórico e os produtos anteriores, ausência de temporários, nova execução e reuso. A quantidade de chamadas depende da plataforma e do tamanho das ferramentas.

Há casos separados para falta de memória na primeira alocação, erro de comando após a escrita e falha de cada uma das cinco restaurações de backup. Quando a restauração falha, o teste usa o backup indicado no aviso e verifica os bytes recuperados. Os testes não simulam perda de energia nem garantem atomicidade em encerramentos abruptos. Os pontos de injeção existem somente na compilação do driver de testes. `--sanitize` instrumenta o motor com ASan e UBSan.

## GitHub Actions

O [workflow](../.github/workflows/sfbuild-v3.yml) executa os sete jobs a cada push na `main`. Um novo push cancela a execução anterior em andamento. Os resultados e logs ficam no Actions.

Em **Actions → SFBuild V3 → Run workflow**, selecione `all`, `linux`, `windows`, `macos` ou `formal`. A seleção `linux` inclui a verificação formal. A opção `scale` afeta o job de cobertura e vem desativada.

## O que cada job verifica

| Ambiente | Testes |
|---|---|
| Ubuntu 24.04 x64 com GCC | Núcleo, suíte completa, 20 rodadas do oráculo incremental e cobertura por módulo com gcov |
| Ubuntu 24.04 x64 com Clang | Núcleo e suíte com ASan, detecção de vazamentos, UBSan, 12 rodadas do oráculo e 5.000 execuções do libFuzzer por leitor |
| Ubuntu 24.04 ARM64 com GCC | Núcleo, suíte nativa e 12 rodadas do oráculo |
| Ubuntu 24.04 x64 com Lean e CBMC | [Contratos e equivalência Lean/C](../tests/formal/README.md), builds em diretórios independentes, verificação simbólica do núcleo, distribuição e campos binários, além do teste C independente. O resumo mostra os limites e os casos por família |
| macOS 15 ARM64 com Apple Clang | Núcleo, API, pool com transporte simulado, recuperação e certificados |
| Windows Server 2025 x64 com MSVC | Núcleo, Win32, compilação, biblioteca estática, link, reuso e limpeza com `cl`, `lib` e `link` |
| Windows Server 2025 x64 com clang-cl | Mesmos testes com `clang-cl`, `llvm-lib` e `lld-link` |

O workflow também executa a campanha incremental com 48 rodadas na baseline do GCC x64, 24 no Clang x64 instrumentado, 36 no GCC ARM64 e 24 no MSVC. As falhas são exercitadas nos dois jobs Linux x64 e no MSVC. Os casos de concorrência também rodam no macOS e no clang-cl.
