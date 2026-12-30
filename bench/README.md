# Benchmarks

Rode na raiz do repositório com Python 3.9+ e GCC ou Clang com interface GNU. No POSIX use `python3`. O comparativo completo também precisa de Ninja, GNU Make (MinGW Make no Windows) e CMake no PATH. Use um disco local e evite outras cargas durante a medição.

```sh
python bench/run.py all --smoke --extra
python bench/run.py masks --tasks 256 --repeat 7 --compile-jobs 4
python bench/run.py compare --units 12 --repeat 5 --jobs 4 --extra
python bench/run.py compare --profiles bench-results/masks.json --tools sf sf-fast ninja
```

`all` executa a varredura e inclui os perfis no comparativo. `--smoke` exercita os extremos (0,0) e (7,3) com cargas pequenas e uma amostra. Serve para conferir a instalação e o funcionamento dos testes. Escolha outro diretório com `--out` para preservar resultados anteriores. A ordem das medições é embaralhada com `--seed` (31 por padrão). Os relatórios JSON incluem plataforma, compilador, digest do header, parâmetros, amostras, mediana e extremos. Podem conter caminhos da máquina.

## Máscaras

O motor usa **balanced (7,3)** por padrão. A combinação **baseline (0,0)** é a referência fixa do oráculo e das pontuações. Os perfis são escolhas de compilação do motor. Não alteram o perfil de compilação do projeto, as leituras de conteúdo, a política de E1 do modo escolhido, os diagnósticos ou o formato de persistência.

| Perfil do motor | `SF_BUILD_OPT_PROFILE` | Busca | Redução |
|---|---|---:|---:|
| balanced (padrão) | `SF_BUILD_OPT_BALANCED` | 7 | 3 |
| baseline | `SF_BUILD_OPT_BASELINE` | 0 | 0 |
| memory | `SF_BUILD_OPT_MEMORY` | 6 | 3 |
| velocity | `SF_BUILD_OPT_VELOCITY` | 0 | 1 |

Para usar a referência, compile a implementação com `-DSF_BUILD_OPT_PROFILE=SF_BUILD_OPT_BASELINE`. Uma máscara definida explicitamente substitui o valor correspondente do perfil. Os valores acima foram selecionados em uma varredura de 128 tarefas no Windows com GCC, três amostras por cenário. Uma nova varredura pode sugerir outras combinações e nunca modifica a biblioteca.

| Macro | Bit | Efeito quando ativo |
|---|---:|---|
| `SF_BUILD_SEARCH_MASK` | 1 | Usa um buffer local na busca de ancestrais para caminhos com menos de 512 bytes. Os demais continuam no heap |
| | 2 | Usa busca linear até 32 entradas explícitas em tarefas com descoberta. O limiar de referência é 8 |
| | 4 | Aumenta de 50% para 75% a ocupação máxima dos mapas antes de expandir |
| `SF_BUILD_REDUCTION_MASK` | 1 | Pré-aloca os índices de produtores e histórico a partir da quantidade de produtos |
| | 2 | Cresce vetores dinâmicos por um fator de 1,5 em vez de 2, arredondando para cima |

Cada variante é compilada em C11 com `-O2`. A qualificação sequencial usa o mesmo caminho de trabalho e o mesmo binário auxiliar em todas as variantes. A saída de cada tarefa deve ser a concatenação exata de uma entrada e 48 headers. O Python a calcula de forma independente. A comparação com (0,0) cobre o histórico completo, os eventos com causas e as contagens de execução, reuso, restauração e commit. Os casos exercitam construção limpa, reuso, recuperação, produto adulterado, edição com tamanho e mtime preservados, alvo parcial, dependência descoberta, transição rápido → normal, plano e checksum inválido. O histórico incremental também precisa coincidir com o de uma reconstrução limpa. Uma divergência rejeita a variante. A falha da referência interrompe a varredura.

As variantes qualificadas compartilham um grafo já construído. Cada tarefa tem 17 entradas explícitas, incluindo 16 dos 48 headers que o arquivo de dependências informa. `--header-bytes` controla o tamanho de cada header. Uma rodada de aquecimento é descartada. As medições usam um processo novo por amostra. O cronômetro cobre só `sf_build`. São quatro cenários com pesos iguais, reuso normal, reuso rápido, plano e edição de uma entrada privativa que executa uma tarefa.

- `ms` mede o tempo decorrido, incluindo a espera do processo auxiliar na edição.
- `rss` mede o pico residente em bytes do processo do motor, incluindo runtime e declarações. Usa o working set no Windows, VmHWM no Linux e rusage quando aplicável. Exclui a memória dos filhos.
- `read` registra os bytes de leitura reportados pelo processo, via ReadTransferCount no Windows e rchar no Linux. Fica nulo onde indisponível. Inclui leituras atendidas em cache e não mede tráfego físico do disco.

Para cada cenário, divide-se a mediana de cada variante pela mediana de (0,0) na mesma métrica. `velocity` minimiza a média geométrica das razões de tempo, `memory` a das razões de memória e `balanced` a média geométrica dos dois índices. O baseline tem índice 1 em todas as métricas. Menor é melhor. Os empates usam o índice combinado e depois a ordem das máscaras. Perfis podem coincidir. Pequenas diferenças podem ser ruído. Repita a varredura com o tamanho de grafo e a máquina de interesse antes de adotar um perfil.

Uma varredura completa bem-sucedida grava `bench-results/masks.json` e três headers locais. O JSON contém também as flags `-D`. Para testar um perfil, inclua apenas um dos headers antes de compilar a implementação.

```c
#include "bench-results/sf_balanced.h"
#define SF_BUILD_IMPLEMENTATION
#include "dist/sf_build_v3.h"
```

## Comparação entre ferramentas

`compare.json` registra o tempo de parede dos comandos completos em milissegundos. Cada rodada usa novos diretórios. A geração dos fontes e das receitas fica fora do tempo. A compilação do driver e a configuração do CMake aparecem separadamente. `clean` significa primeira construção com a receita disponível, sem esvaziar o cache do sistema operacional.

Todos compilam o mesmo programa com um arquivo principal e `--units` módulos C, o mesmo compilador, `-std=c11 -O0` e o mesmo limite de paralelismo. Os geradores podem adicionar opções e etapas próprias. O teste executa o programa após cada comando e confere o valor de cada módulo fora do tempo medido. Uma saída incorreta interrompe a comparação. As edições aguardam a mudança de segundo para evitar ambiguidades em ferramentas baseadas em timestamps.

| Coluna | Operação |
|---|---|
| `clean`, `noop` | Primeira construção e repetição sem mudanças |
| `source`, `header` | Edição de um módulo e depois do header comum aos módulos |
| `missing` | Remoção apenas do executável. Nos modos de cache, uma rodada adicional fora do cronômetro confirma a restauração |
| `configure` | Configuração de CMake com Ninja ou Make. As demais colunas dessas linhas usam `cmake --build` |
| `plan`, `certify`, `check-certificate`, `verify` | Com `--extra`, comandos próprios do SFBuild normal sobre o grafo atual |
| `import` | Com `--extra`, recuperação integral em outro workspace com cache compartilhado somente para leitura, exigindo zero compilações. Inclui emissão das estatísticas JSON |

Use `--tools` para escolher entre `sf` (balanced), `sf-reference` (baseline), `sf-fast`, `sf-cache`, `sf-shared`, `ninja`, `make`, `cmake-ninja` e `cmake-make`. As duas opções de cache do SFBuild usam o modo normal. Os perfis importados com `--profiles` incluem o padrão e a referência e só aparecem uma vez por máscara distinta. O campo `masks` do JSON identifica cada combinação. O modo rápido dispensa E1. O comparativo mede trabalho observado nas receitas de teste e não estabelece equivalência entre as garantias das ferramentas.
