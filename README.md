# SFBuild

Motor de build incremental em C11 distribuído como [um único header](dist/sf_build_v3.h). Descreva tarefas, suas entradas e saídas em C. O motor resolve a ordem de execução, reaproveita produtos válidos e explica recompilações.

| Para | Consulte |
|---|---|
| Testar o primeiro projeto | [Exemplo mínimo](examples/hello/build.c) |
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
./build run -j4 --stats
./build --stats
./build impact -- src/greeting.h
./build verify
./build clean
```

No PowerShell com MinGW, use o mesmo exemplo.

```powershell
Set-Location examples/hello
gcc -std=c11 -O2 -I../../dist build.c -o build.exe
.\build.exe run --stats
.\build.exe --stats
```

A primeira execução deve exibir `Olá, SFBuild V3!`. A segunda deve reutilizar as três tarefas.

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

## Comandos

| Comando | Efeito |
|---|---|
| `build`, `build -- produto` | Constrói tudo ou o fechamento dos produtores do alvo |
| `distributed --worker=local,2 --executor-id=dev-v1` | Usa um pool. Acrescente `--worker=builder,4` para um alias SSH com quatro slots |
| `recover` | Lista tickets pendentes em JSON Lines. Veja [recuperação remota](docs/receitas.md#recuperação-remota) antes de liberar o estado |
| `plan` | Prevê as ações sem iniciar processos ou escrever estado. Um consumidor pendente pode vir a ser reutilizado |
| `why -- app` | Explica as decisões para o alvo e os seus produtores. Com `--json`, emite eventos estruturados em stderr |
| `provenance -- app` | Escreve em stdout uma linha JSON por produto, com origem, entradas e comparação entre histórico e observação atual |
| `certify -- app.sf3c` | Emite um certificado do grafo completo quando todas as tarefas podem ser reutilizadas |
| `check-certificate -- app.sf3c` | Confere o certificado e o workspace, mesmo sem histórico. Retorna 3 se as condições de reuso não forem satisfeitas |
| `rebuild` | Força execução sem apagar antes os últimos produtos aceitos |
| `verify` | Força duas execuções com o mesmo lock e compara ações e produtos. Só a segunda pode publicar o histórico |
| `clean` | Valida todo o inventário antes de remover produtos e histórico. Preserva cache, lock e diretórios auxiliares |
| `run -- args...` | Compila e encaminha argumentos e código de retorno |
| `watch --interval-ms=500 --rounds=3` | Executa três rodadas. Omitir `--rounds` mantém a observação ativa |
| `targets`, `compdb` | Emitem os caminhos ou a base de comandos de compilação |
| `graph`, `impact -- caminho`, `consumers -- caminho` | Emitem JSON Lines. Uma descoberta ainda sem evidência válida gera impacto possível |

O perfil padrão usa `.sf-v3/app` para o estado em Linux e `.sf-v3/app.obj` para os objetos. Os perfis `debug`, `release`, `size` e `sanitize` têm caminhos próprios. Exemplos de opções são `--profile=debug`, `-j4`, `-k`, `--cache`, `--explain`, `--json`, `-q` e `--stats`. Os eventos de `--json` vão para stderr. Diagnósticos de ferramentas externas também podem aparecer nesse fluxo. Para um consumidor estruturado use `SF_Observer`. O plano e as consultas leem um snapshot sem lock e pressupõem estabilidade durante a consulta.

Um certificado registra as condições de reuso para um diretório de trabalho confiável. Não tem assinatura digital. Use `certify` após um build aceito e `check-certificate` para conferir os produtos mesmo sem o histórico local.

## Desenvolvimento

Com Python 3.9+ e GCC, rode `python tools/check.py` na raiz para verificar o header e executar a suíte nativa. No Linux e no macOS, use `python3`. Para gerar o header após editar [src/](src/), execute `python tools/amalgamate.py`. A [suíte formal](tests/formal/README.md) usa Lean e CBMC e pode ser executada separadamente.
