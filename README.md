# SFBuild

Motor de build incremental em C11 distribuído como [um único header](dist/sf_build_v3.h). Descreva tarefas, suas entradas e saídas em C. O motor resolve a ordem de execução, reaproveita produtos válidos e explica recompilações.

| Para | Consulte |
|---|---|
| Criar um aplicativo com testes nomeados | [Exemplo mínimo](examples/hello/build.c) |
| Ligar uma biblioteca estática a um executável | [Receita com dois alvos](examples/library/build.c) |
| Gerar fontes antes de compilar | [Gerador em C](examples/native/build.c) |
| Definir tarefas, bibliotecas e workers | [Receitas e execução](docs/receitas.md) |
| Compartilhar resultados entre diretórios | [Cache compartilhado](docs/cache.md) |
| Entender o motor e o histórico | [Arquitetura](docs/arquitetura.md) |
| Gerar o header, preparar ferramentas e testar | [Desenvolvimento](docs/desenvolvimento.md) |
| Verificar os contratos e seus limites | [Equivalência Lean/C](tests/formal/README.md) |

## Primeiro build

Na raiz do repositório, use GCC ou Clang em Linux ou macOS.

```sh
cd examples/hello
cc -std=c11 -O2 -I../../dist build.c -o build
./build plan
./build run --jobs 4
./build
./build test --list
./build test greeting
./build impact -- src/greeting.h
./build verify
./build clean
```

No PowerShell com MinGW, use o mesmo exemplo.

```powershell
Set-Location examples/hello
gcc -std=c11 -O2 -I../../dist build.c -o build.exe
.\build.exe run --jobs 4
.\build.exe
```

A primeira execução deve exibir `Olá, SFBuild V3!`. Na segunda, procure `Up to date` e `3 reused, 0 executed, 0 failed`. O tempo em milissegundos varia por máquina.

## Criar um projeto

Em um diretório novo, copie [sf_build_v3.h](dist/sf_build_v3.h) e [sf.c](tools/sf.c). Com GCC ou Clang, execute os comandos abaixo. No PowerShell com MinGW, use `gcc` em lugar de `cc` e acrescente `.exe` aos nomes dos executáveis.

```sh
cc -std=c11 sf.c -o sf
./sf init
cc -std=c11 build.c -o build
./build doctor
./build test --compdb
./build watch --fast
```

`init` cria `src/main.c` e uma receita que se recompila quando `build.c` ou o header fica mais recente que o executável. Se um dos dois arquivos de destino já existir, o comando preserva ambos. Veja [receitas, testes e arena](docs/receitas.md#receita-do-projeto).

## Usar em outro projeto

Para um projeto com fontes em `src/`, copie o header para o diretório da receita e crie `build.c`.

```c
#define SF_BUILD_IMPLEMENTATION
#define SF_BUILD_CLI
#include "sf_build_v3.h"

int main(int argc, char **argv) {
    SF_Project app = {
        .sources = "src",
        .output = "meu_app",
        .flags = SF_ARGS("-std=c11", "-Wall", "-Wextra")
    };
    return sf_project_main(argc, argv, app);
}
```

Compile a receita com `cc -std=c11 -O2 build.c -o build`. Declare `SF_BUILD_IMPLEMENTATION` em uma única unidade de tradução antes de incluir outros headers. A CLI é opcional. Em um programa hospedeiro, use `sf_project` ou `sf_build` e leia o `SF_Report` retornado. Todos os ponteiros das declarações são emprestados. `SF_ARGS` produz um literal composto com duração limitada ao bloco C que o contém.

## Projetos com vários alvos

Use `SF_Builder` para declarar alvos aos poucos e guardar referências estáveis. O exemplo abaixo espera fontes em `lib/` e `src/`, com headers em `include/`. Para um projeto pronto para compilar, veja [examples/library](examples/library/build.c).

```c
#define SF_BUILD_IMPLEMENTATION
#define SF_BUILD_CLI
#include "sf_build_v3.h"

int main(int argc, char **argv) {
    SF_Builder b = {0};
    SF_Target *math = sf_library(&b, "math");
    sf_sources_add(math, "lib");
    sf_include(math, "include");

    SF_Target *app = sf_executable(&b, "demo");
    sf_sources_add(app, "src");
    sf_include(app, "include");
    sf_link(app, math);
    sf_test(&b, "smoke", app);
    return sf_builder_main(argc, argv, &b);
}
```

`./build math` produz a biblioteca. `./build run demo` constrói o programa com suas dependências e o executa. `./build test smoke` seleciona o teste. A [receita com gerador](examples/native/build.c) usa `sf_native_main` para obter a mesma CLI com alvos e tarefas explícitos. Veja [como escolher a API](docs/receitas.md#uma-cli-para-três-apis).

## Comandos

O executável da receita aceita alvos diretamente. Por exemplo, `./build app`, `./build src/main.c --jobs 2` e `./build why app`. Use `--` para nomes que coincidam com comandos ou opções. Em `run`, os argumentos do aplicativo continuam depois de `--`.

| Comando | Efeito |
|---|---|
| `build`, `build produto` | Constrói tudo ou o fechamento dos produtores do alvo |
| `build src/main.c` | Compila apenas o objeto dessa fonte. Quando a mesma fonte gera vários objetos, use o caminho do objeto desejado |
| `help why`, `why --help` | Mostram a sintaxe e o uso do comando |
| `doctor` | Confere fontes, caminhos das ferramentas, grafo, histórico e pendências remotas sem compilar |
| `test --list` | Lista os nomes dos testes sem compilar o aplicativo |
| `test [-k] [nomes...]` | Executa os testes selecionados, ou todos se nenhum nome for informado. Com `-k`, continua após uma falha |
| `build --fast` | Pula a segunda leitura de validação e grava produtos provisórios para desenvolvimento |
| `distributed --worker=local,2 --executor-id=dev-v1` | Usa um pool. Acrescente `--worker=builder,4` para um alias SSH com quatro slots |
| `recover` | Lista tickets pendentes em JSON Lines. Veja [recuperação remota](docs/receitas.md#recuperação-remota) antes de liberar o estado |
| `plan` | Prevê as ações sem executar tarefas do projeto. Um consumidor pendente pode vir a ser reutilizado |
| `why app` | Mostra causas e dependências pendentes. Use `-v` para ver acertos ou `--json` para obter os eventos estruturados em stderr |
| `provenance app` | Escreve em stdout uma linha JSON por produto, com origem, entradas e comparação entre histórico e observação atual |
| `certify -- app.sf3c` | Emite um certificado do grafo completo quando todas as tarefas podem ser reutilizadas |
| `check-certificate -- app.sf3c` | Confere o certificado e o workspace, mesmo sem histórico. Retorna 3 se as condições de reuso não forem satisfeitas |
| `rebuild` | Força execução sem apagar antes os últimos produtos aceitos |
| `verify` | Força duas execuções com o mesmo lock e compara ações e produtos. Só a segunda pode publicar o histórico |
| `clean` | Valida todo o inventário antes de remover produtos e histórico. Preserva cache, lock e diretórios auxiliares |
| `run [alvo] -- args...` | Compila e executa o alvo. Informe o nome se houver vários executáveis |
| `watch --interval-ms=500 --rounds=3` | Executa três rodadas. Rodadas ociosas ficam silenciosas por padrão. Omita `--rounds` para observar continuamente |
| `targets`, `compdb` | Emitem os caminhos ou a base de comandos de compilação. `targets -v` também mostra os nomes em stderr |
| `build --compdb` | Mantém `compile_commands.json` para o clangd e outras ferramentas. Também funciona com `rebuild`, `run`, `watch` e `test` |
| `graph`, `impact -- caminho`, `consumers -- caminho` | Emitem JSON Lines. Uma descoberta ainda sem evidência válida gera impacto possível |

O perfil padrão usa `.sf-v3/app` para o estado em Linux e `.sf-v3/app.obj` para os objetos. Os perfis `debug`, `release`, `size` e `sanitize` têm caminhos próprios. O plano e as consultas leem um snapshot sem lock e pressupõem estabilidade durante a consulta.

Um certificado registra as condições de reuso para um diretório de trabalho confiável. Não tem assinatura digital. Use `certify` após um build aceito e `check-certificate` para conferir os produtos mesmo sem o histórico local.

## Modo rápido para desenvolvimento

```sh
./build run --fast
./build watch --fast --jobs 4
./build why
./build
```

O build normal executa cada tarefa pendente uma vez. Depois, relê as entradas, as ferramentas e os produtos para confirmar que o resultado continua válido (E1). Só `verify` executa o grafo duas vezes. Use `--fast` para dispensar E1 durante o desenvolvimento. Na API C, passe `(SF_Request){.fast = true}` a `sf_build` ou `sf_project`.

O próximo build rápido pode reutilizar as saídas provisórias. Uma edição que persiste costuma ser detectada na próxima rodada. Se o arquivo mudar e voltar ao conteúdo anterior enquanto o compilador o lê, um resultado obsoleto pode sobreviver a várias rodadas rápidas. **Para produção, rode o build sem `--fast`**. O motor refaz as tarefas provisórias solicitadas ou recupera resultados de um cache compartilhado confiável quando configurado. As tarefas já validadas continuam elegíveis para reuso.

Use `why` para identificar as tarefas que o build normal precisa refazer e `why --fast` para ver a decisão de desenvolvimento. A opção também funciona com `plan`, `provenance`, `rebuild` e `distributed`. O resumo indica `[fast]`, as estatísticas JSON incluem `fast` e a proveniência indica `provisional` por produto.

Combinar `--fast` com `--cache`, cache compartilhado, `verify`, `certify` ou `check-certificate` gera erro de uso. A emissão de um certificado permanece pendente enquanto o grafo contiver resultados provisórios. O comando `clean` normal cobre os dois modos.

## Progresso e diagnóstico

`--jobs 4`, `--jobs=4`, `-j 4` e `-j4` limitam a execução a quatro tarefas simultâneas. O valor aceito vai de 1 a 1.000.000. Use `--` antes dos argumentos de um programa, como em `./build run --jobs 4 -- --jobs 2`.

O indicador `[k/n]` conta decisões na ordem do escalonador. O total inclui os produtores dos alvos solicitados. Uma tarefa com várias saídas conta uma vez. O reuso avança o contador mesmo quando sua linha está oculta. Use `--explain` para ver essas decisões. Cada rodada de `watch` e cada passagem de `verify` reinicia o progresso.

O resumo em `stderr` inclui o tempo da rodada de build, sem o tempo dos testes ou do programa. `executed` conta os comandos iniciados, inclusive os que falharam. `restored` aparece quando o motor recupera produtos do cache. `--stats` substitui o resumo pelas métricas detalhadas e inclui `elapsed_ms` no JSON. `-q` oculta o progresso e o resumo padrão, preservando avisos e erros. `-v` ou `--verbose` mostra os argumentos expandidos. Eles podem conter segredos.

Com `--json`, os eventos incluem `total`. Os eventos `plan`, `start`, `reuse` e `restore` de uma tarefa também incluem `current`. Erros de uso retornam código 2 e indicam a opção ou combinação recusada. Ferramentas externas também podem escrever em `stderr`. Para receber apenas eventos do motor, use [SF_Observer](docs/receitas.md#diagnósticos-na-api-c).

## Benchmarks

O motor usa `balanced` (7,3) por padrão. A referência fixa é `baseline` (0,0). Use `python bench/run.py masks` para avaliar as 32 combinações e gerar perfis locais. Para comparar o SFBuild com Ninja, GNU Make e CMake com os dois geradores, rode `python bench/run.py compare --extra`. O [guia de benchmarks](bench/README.md) descreve os perfis, cenários, oráculos e limites das medições.

## Desenvolvimento

Com Python 3.9+ e GCC, rode `python tools/check.py` na raiz para verificar o header e executar a suíte nativa. No Linux e no macOS, use `python3`. Para gerar o header após editar [src/](src/), execute `python tools/amalgamate.py`. A [suíte formal](tests/formal/README.md) usa Lean e CBMC e pode ser executada separadamente.

Para testar os leitores de dependências, histórico, certificados, cache e diário de propriedade com Clang, execute `python tests/fuzz/run.py`. O [guia de fuzzing](docs/desenvolvimento.md#fuzzing-estrutural) explica como limitar a campanha e reproduzir falhas.

Para comparar builds incrementais com builds limpos e testar processos concorrentes, cancelamentos, falhas de I/O, interrupções abruptas, recuperação de estado e falta de memória, execute `python tests/stress/run.py`. Veja [como repetir uma sequência de edições](docs/desenvolvimento.md#fuzzing-incremental-concorrência-e-recuperação).
