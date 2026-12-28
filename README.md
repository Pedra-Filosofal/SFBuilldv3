# SFBuild 3.0.0-alpha.6

Motor de build incremental em C11. A distribuição é um único header, `dist/sf_build_v3.h`. O código-fonte, o gerador, três receitas e a suíte de testes estão neste pacote.

**Alpha 6** permite verificar um build sem consultar o histórico local, inspecionar a origem de cada produto e localizar a causa de uma recompilação. O [guia da Alpha 6](ALPHA6.md) cobre os quatro novos comandos e a API C. Recompile todas as unidades que usam o header, pois `SF_Request` e `SF_Event` ganharam campos. Históricos e caches da Alpha 5 continuam utilizáveis. O certificado registra condições de reuso em um workspace confiável e não possui assinatura digital.

**Alpha 5** acrescenta um pool de execução local e por SSH, recuperação de tickets sob o lock da sessão e toolchains GNU, MSVC e clang-cl por alvo. O [guia da Alpha 5](ALPHA5.md) mostra como testar, distribuir tarefas e recuperar uma sessão interrompida. Recompile todas as unidades que usam a API. Novos campos em `SF_Toolchain`, `SF_Request` e `SF_Report` alteram o layout em memória. Prefira inicializadores designados e inicialização por zero. O formato `SF3H` versão 2 e as chaves locais de ações GNU sem pool continuam compatíveis com a Alpha 4.1.

**Alpha 4.1** — A publicação grava uma lista de dependências por chave de busca. O adaptador usa `ar rcs` por padrão em todas as plataformas. A API e o formato do histórico da Alpha 4 foram mantidos. Recompile a receita para usar o novo header. Os resultados e os critérios da revisão estão em [ALPHA4.md](ALPHA4.md). A [demonstração](#experimento-reproduzível) usa duas cópias isoladas do mesmo projeto.

**Atualização da Alpha 3** — Substitua o header e recompile todas as unidades que usam a API. A Alpha 4 lê o histórico anterior e mantém a identificação dos produtos. As novas chaves de ação causam uma recompilação inicial se não houver resultado compatível no cache novo. O próximo commit escreve `SF3H` versão 2. Para retornar à Alpha 3, use outro workspace ou rode `clean` com a Alpha 4 antes de trocar o header. Evite alternar as versões sobre o mesmo estado. Perfis de arquivos `.exe` passam a manter a extensão no final, como em `app.release.exe`.

## Primeiro build

Em Linux, a partir da raiz deste pacote, com GCC instalado, execute os comandos abaixo.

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

A primeira execução deve exibir `Olá, SFBuild V3!`. A segunda deve reutilizar as três tarefas. Para um projeto com fontes em `src/`, copie o header para o diretório da receita e crie `build.c`.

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
| `recover` | Lista tickets pendentes em JSON Lines. Veja [como confirmar a interrupção](ALPHA5.md#recuperação-remota) antes de liberar o estado |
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

## Cache compartilhado por ação

O cache compartilhado é opcional. Duas cópias do projeto podem usar um diretório comum em um volume montado ou uma réplica do mesmo conteúdo. Cada cópia mantém seu próprio histórico, lock e saídas. O consumidor pode começar sem nenhum arquivo de estado.

### Experimento reproduzível

Em Linux com Python 3 e GCC, execute a demonstração a partir da raiz do pacote.

```sh
python3 examples/shared/demo.py
```

O programa cria duas cópias temporárias de `hello` e compila a receita. A segunda cópia tem acesso somente para leitura ao cache. O teste compara os executáveis byte a byte e executa os dois.

| Etapa | Processos iniciados | Ações importadas | Reusos locais | Ações gravadas |
|---|---:|---:|---:|---:|
| A com cache vazio | 3 | 0 | 0 | 3 |
| B sem histórico | 0 | 3 | 0 | 0 |
| B sem mudanças | 0 | 0 | 3 | 0 |
| B com uma edição | 2 | 0 | 1 | 0 |
| B após reverter a edição | 0 | 2 | 1 | 0 |

### Configuração

Na CLI, use as duas opções em conjunto. Troque o diretório e o identificador de compatibilidade pelos valores do seu projeto. O caminho precisa ser absoluto, canônico, fora da pasta do projeto e sem links simbólicos. Um agente de CI que só consome artefatos pode usar `--cache-read-only`.

```sh
./build --shared-cache=/mnt/sf-cache --cache-scope=hello-linux-x86_64-glibc2.41-gnu-gcc14-sdk1 --stats
./build --shared-cache=/mnt/sf-cache --cache-scope=hello-linux-x86_64-glibc2.41-gnu-gcc14-sdk1 --cache-read-only --stats
```

A API aceita a mesma configuração em `sf_build`, `sf_project` e `sf_native_build`.

```c
SF_Request request = {
    .jobs = 4,
    .cache = true,
    .shared = {
        .directory = "/mnt/sf-cache",
        .scope = "hello-linux-x86_64-glibc2.41-gnu-gcc14-sdk1",
        .read_only = false
    }
};
SF_Report report = sf_native_build(&projeto, request);
```

`.cache = true` ativa o cache local de reparo. O compartilhado funciona também se essa opção estiver desligada. Ao combinar os dois, o motor tenta primeiro o reuso local, depois o reparo local e, por último, a importação compartilhada. Sem resultado utilizável, executa a receita.

**Use um diretório confiável.** Quem grava nesse diretório pode fornecer executáveis. Os checksums detectam danos acidentais e não autenticam os autores. O identificador `scope` estabelece compatibilidade lógica e não controla acesso. Restrinja a escrita no sistema de arquivos. A publicação usa arquivos temporários, substituição por rename e locks de escrita por faixa de chaves. O volume precisa oferecer essas operações entre os participantes. No POSIX, os arquivos temporários e locks têm permissões privadas por padrão. Contas distintas podem usar uma conta de serviço ou uma réplica legível pelos consumidores.

**Cache de grupo no POSIX** — Use `--cache-group` ou `.shared.group_access = true` em todos os produtores. Prefira uma raiz dedicada e vazia pertencente ao grupo autorizado, com modo `2770`. Dentro dela o SFBuild cria diretórios com `2770` e publica registros, objetos e locks com `0660`. O bit setgid mantém o grupo nos novos itens. Se o motor criar a raiz, o grupo vem do diretório pai com setgid ou do processo. Diretórios existentes, ancestrais, entradas privadas preexistentes e o estado local preservam suas permissões. Verifique o grupo da raiz antes de distribuir o acesso. O modo `--cache-read-only` restringe o que o SFBuild faz. Para impor leitura apenas, configure também as permissões do volume.

A `umask` do processo participa das chaves local e compartilhada em POSIX, mesmo com `environment` explícito. O Linux consulta `/proc/thread-self/status`. Se essa informação não estiver disponível, um filho isolado consulta a máscara herdada. A máscara do hospedeiro permanece intacta. Para compartilhar resultados, configure máscaras iguais e políticas de ACL equivalentes nos agentes. A permissão do arquivo armazenado no CAS é independente do modo da saída restaurada.

**Contrato de portabilidade.** Ao definir `scope`, a receita declara independência do caminho absoluto da pasta de trabalho e equivalência de SDK, ABI, plataforma de destino, ferramentas implícitas e configurações relevantes. Troque o identificador se qualquer dessas premissas mudar. Evite compartilhar resultados com caminhos absolutos de depuração, timestamps voláteis ou tuning dependente da CPU sem garantir equivalência. O motor inclui a plataforma hospedeira, o conteúdo do executável invocado, os argumentos, a identidade da toolchain, entradas com suas projeções, saídas ordenadas e o ambiente observado. A chave local continua associada à pasta atual. Ativar, desativar ou mudar o acesso ao cache preserva a chave local. Uma execução ou importação com escopo registra esse vínculo por produto. Um escopo explícito diferente invalida o produto vinculado. Para identificar mudanças de SDK mesmo sem cache, preencha `toolchain.identity`. O motor diferencia FreeBSD, NetBSD, OpenBSD, DragonFly, Android e Linux. No Linux, registra a versão da glibc usada na compilação do motor quando disponível. Outras libcs podem compartilhar a categoria `non-glibc`. Identifique no `scope` a libc, o sistema de destino, a ABI, o SDK e as ferramentas implícitas.

O padrão observa **todo o ambiente**. Diferenças em `PWD`, `HOME`, `PATH` ou na ordem das variáveis podem impedir o compartilhamento. A demonstração fornece aos dois processos um ambiente pequeno e idêntico. Outra opção é selecionar variáveis em `environment` se a receita garantir independência de todas as omitidas. A seleção modifica a chave e preserva o ambiente herdado pelas ferramentas.

### Importação e publicação

1. Para tarefas com depfile GNU ou JSON do MSVC, o motor procura uma lista de dependências a partir das entradas explícitas, da receita e dos nomes presentes nas raízes de busca. Ele relê os arquivos indicados na máquina atual e calcula a chave completa. A lista é uma pista. Uma dependência alterada não autoriza o uso do resultado anterior. Declare todas as raízes mutáveis, inclusive as que podem ganhar headers opcionais.
2. O registro da ação informa os digests e os modos das saídas. O armazenamento endereçado por conteúdo (CAS) usa BLAKE2b-256 dos bytes. Dois arquivos com os mesmos bytes e permissões distintas podem compartilhar um objeto. Para `SF_TREE`, o inventário inclui diretórios vazios, caminhos e modos. Cada arquivo da árvore usa o mesmo CAS.
3. O motor prepara todo o grupo, verifica os objetos, preserva saídas que já correspondem ao registro e só então inicia as substituições. Um registro ausente, incompleto ou danificado causa execução local. Uma falha depois de iniciada a instalação entra no fluxo de rollback. O motor recalcula as chaves importadas em E1 antes de aceitar o build.
4. Depois do commit local, o motor publica os objetos, os inventários de árvores, os registros de ação e as listas de dependências. Falha de publicação gera aviso e preserva o build local aceito. Se duas execuções aceitas produzirem resultados diferentes para a mesma chave, um marcador de conflito bloqueia novas importações dessa chave. Corrija a receita e use um escopo novo.

O diretório `sf3-v1` contém `cas`, `actions`, `deps`, `trees`, `locks` e `conflicts` conforme o uso. A Alpha 4.1 conserva uma lista de dependências por chave de busca. O produtor verifica a lista existente sob lock antes de publicar uma substituição atômica. Quando existem várias listas em um registro da Alpha 4, o leitor valida o registro inteiro e utiliza apenas a primeira. Alternar entre listas diferentes pode exigir nova compilação de uma unidade, mesmo se o manifesto anterior continuar no cache. A chave completa ainda é recalculada com os arquivos locais. Os formatos de ação e de objeto são compatíveis no diretório `sf3-v1`, mas as chaves novas separam ações e índices da Alpha 3. Um CAS existente pode fornecer os mesmos bytes. `plan` e consultas não procuram resultados compartilhados. `clean` preserva o cache. `rebuild` e `verify` forçam a execução e só publicam resultados aceitos. Para popular um cache vazio quando o histórico local já está atualizado, use `rebuild`. O modo somente leitura impede a escrita no cache compartilhado, inclusive nessas operações.

| Contador em `SF_Report` e `--json --stats` | Significado |
|---|---|
| `shared_hits` | Tarefas restauradas do cache compartilhado, também contadas em `restored` |
| `shared_misses` | Consultas sem resultado utilizável |
| `shared_stores` | Ações publicadas ou confirmadas no cache após o commit |
| `shared_skipped` | Tarefas pendentes excluídas da consulta por sua política ou ferramenta |

Tarefas com host fixado por `SF_Exec.host`, entradas `SF_STAMP` e ferramentas sem bytes legíveis ficam fora do compartilhamento. O pool aceita cache compartilhado com identidade de execução e escopo de cache explícitos. Depfiles com caminhos não canônicos ou absolutos dentro do projeto não são exportados. As árvores compartilhadas têm limite de 128 níveis abaixo da raiz e exigem, em POSIX, leitura, escrita e travessia dos diretórios pelo proprietário. O transporte é por arquivos. Não há servidor HTTP, coleta automática de objetos órfãos ou autenticação de rede.

## Receitas fora do adaptador C

Veja `examples/dag/build.c`. A receita declara um consumidor antes do produtor. O motor calcula a ordem, ordena linhas com `sort` e copia o resultado com `cp`. Se a entrada for apenas reordenada, o produtor volta a rodar e o consumidor reutiliza o resultado anterior.

```sh
cd examples/dag
cc -std=c11 -O2 -I../../dist build.c -o build
./build
cat out/result
./build
```

Cada `SF_Task` declara as entradas e um vetor de argumentos terminado por NULL. Para uma saída, use `.output`, `.policy.publication` e o argumento inteiro `{out}`. Uma árvore exclusiva `SF_TREE` agrupa arquivos consumidos como uma unidade. Para `SF_DEP_GNU`, inclua também `{dep}` e gere um depfile de regra única com alvo `sf`. A receita é código confiável. O comando só pode escrever nos caminhos temporários fornecidos, deve encerrar todas as escritas ao sair e gerar o mesmo resultado independentemente do nome temporário.

## Múltiplas saídas

Um gerador pode produzir um arquivo C e um header na mesma execução. Neste exemplo, `./gerador` recebe o arquivo de entrada e os dois destinos temporários.

```c
SF_Output arquivos[] = {
    {"gen/answer.c", SF_FILE},
    {"gen/answer.h", SF_FILE}
};
SF_Projection projecoes[] = {SF_CONTENT};
SF_Task gerar = {
    .inputs = SF_ARGS("src/number.txt"),
    .projections = projecoes,
    .projection_count = 1,
    .outputs = arquivos,
    .output_count = 2,
    .argv = SF_ARGS("./gerador", "src/number.txt", "{out:0}", "{out:1}")
};
```

Use `.outputs` e `.output_count` juntos, deixe `.output` nulo e mantenha `.policy.publication` em zero. Cada `SF_Output` escolhe `SF_FILE`, `SF_PROGRAM` ou `SF_TREE`. A numeração começa em zero. `{out}` equivale a `{out:0}`. Cada posição deve aparecer uma única vez, como argumento completo. O grafo recusa nomes duplicados, produtos aninhados e ciclos, inclusive por uma saída secundária.

- Selecionar `gen/answer.h` em `SF_Request.targets` solicita a tarefa inteira. O relatório contabiliza tarefas. `SF_GRAPH` emite um evento de produto para cada caminho.
- A lista ordenada de saídas e seus tipos fazem parte da identidade da ação. Cada caminho tem sua própria evidência de conteúdo. Se apenas o header mudar, um consumidor exclusivo do arquivo C pode ser reutilizado.
- O executor valida todas as saídas temporárias antes da primeira substituição. Libera consumidores após concluir a instalação do grupo. As substituições individuais são visíveis a outros processos. Em caso de falha, o motor tenta restaurar os produtos em ordem inversa.
- Com `.cache = true`, o reparo preserva as saídas válidas e verifica todos os arquivos de cache necessários antes de instalar qualquer um. Quando há apenas reparo local, `restored` aumenta, o resultado é `SF_EXECUTED` e `commits` permanece zero. O motor ainda faz a validação independente em E1. Se outra tarefa produzir evidência nova, há um commit na rodada. Uma árvore danificada ou um arquivo ausente no cache local pode ser recuperado do compartilhado ou exigir execução.

## Projeções por entrada

Sem `.projections`, todas as entradas usam `SF_DEFAULT`. Quando presente, o vetor deve ter uma posição por entrada, na mesma ordem, com o tamanho em `.projection_count`. A projeção é uma declaração sobre o que o comando usa. Por exemplo, `SF_CONTENT` seria inadequado para uma ferramenta que copia as permissões da entrada.

| Projeção | O que pode invalidar o consumidor |
|---|---|
| `SF_DEFAULT` | Conteúdo e bits de permissão em POSIX |
| `SF_CONTENT` | Bytes do arquivo ou nomes, tipos e bytes dos arquivos de uma árvore |
| `SF_STAMP` | Metadados observados pela plataforma, como tamanho, modo, identidade do arquivo e tempos de modificação e alteração |
| `SF_EXISTS` | Criação ou remoção de um arquivo externo opcional |

A seleção de projeção faz parte da ação. Um depfile que repete uma entrada explícita respeita a projeção dela. Para as demais descobertas vale `SF_DEFAULT`. A observação de metadados pode dispensar a leitura dos bytes de uma entrada externa. Se outro consumidor exigir conteúdo, o motor confirma que a leitura corresponde à mesma observação. Metadados indistinguíveis podem esconder edições sob `SF_STAMP`.

Toda saída declarada de um produtor é obrigatória e passa por verificação completa. O consumidor de um produto gerado recebe os metadados do destino instalado. No `verify`, cada rodada valida seus próprios metadados. Na comparação entre as duas rodadas, o motor usa o conteúdo e o modo dos produtos gerados no lugar de suas identidades físicas, que mudam a cada substituição. Alterações nas ferramentas, no ambiente observado e nos diretórios de busca ainda podem exigir execução.

## Executáveis e bibliotecas

O exemplo `examples/native/build.c` usa o próprio executável da receita como gerador de dois arquivos. A API compila o C gerado, monta uma biblioteca estática e a liga ao aplicativo. Na raiz do pacote, em Linux com GCC e `ar`, rode os comandos abaixo.

```sh
cd examples/native
cc -std=c11 -O2 -I../../dist build.c -o build
./build
./bin/app
./build
./build verify
./build clean
```

O aplicativo imprime `42`. O primeiro build executa cinco tarefas. O seguinte reutiliza as cinco. Para observar a recompilação parcial, altere o número em `src/number.txt` e rode `./build` de novo antes de limpar. O objeto de `src/main.c` continua válido.

`sf_native_build(&projeto, pedido)` recebe um `SF_Native` e o mesmo `SF_Request` de `sf_build`. Aponte `.targets` para um vetor de `SF_NativeTarget` com tamanho `.count`. Uma declaração pode usar bibliotecas definidas mais adiante. O grafo resolve a ordem pelo caminho de cada produto.

| Tipo de alvo | Comando padrão do driver GNU |
|---|---|
| `SF_EXECUTABLE` | Driver C, objetos, bibliotecas ordenadas e `link_flags` |
| `SF_ARCHIVE` | Operação `rcsD` ou `rcs` conforme `archive_mode` |
| `SF_SHARED_LIBRARY` | Compilação com `-fPIC` e link com `-shared` |

- `SF_Unit` associa `source` e `object`. As opções `flags` da unidade vêm depois das opções do alvo. Declare headers gerados em `inputs` para o grafo conhecê-los antes da primeira compilação.
- `SF_Native.tasks` e `task_count` incluem tarefas personalizadas no mesmo grafo. Em `roots` declare as árvores de fontes mutáveis. `includes` também acrescenta `-I` ou `/I` conforme o driver. Mantenha produtos gerados fora dessas árvores. O exemplo usa um header ao lado do C gerado.
- `cc`, `linker`, `archiver`, `toolchain.identity` e `execution` são definidos por alvo. Em modo GNU, use um driver compatível com GCC como `linker`. Para MSVC e clang-cl, configure o linker no estilo de `link.exe` e consulte as [toolchains por alvo](ALPHA5.md#toolchains-por-alvo). `libraries` contém caminhos de arquivos na ordem de ligação. Os argumentos e caminhos para localizar bibliotecas compartilhadas em tempo de execução ficam a cargo da receita.
- `sf_native_visit` expõe as declarações traduzidas para inspeção durante o callback. Os ponteiros temporários expiram no retorno. Use `.mode = SF_CLEAN` em `sf_native_build` para limpar o inventário inteiro. A CLI `sf_project_main` continua dedicada ao projeto C por diretório.

## Decisões da arquitetura

| Módulo em `src/` | Responsabilidade |
|---|---|
| `api.inc`, `core.inc` | Contratos e decisões puras `sf_decide` e `sf_accept`. Os diagnósticos são valores |
| `graph.inc` | Índice de produtores, validação de propriedade, grafo CSR, ordem de Kahn e demanda parcial |
| `observation.inc`, `env.inc` | Uma tabela de observações por época. A reobservação de aceitação usa tabelas novas |
| `execution.inc`, `scheduler.inc` | Fila de prontas, graus restantes, processos ativos e evidências produzidas. Libera consumidores após sucesso |
| `runner.inc`, `process_wait.inc`, `ssh.inc` | Execução local ou via SSH e coleta dos processos pertencentes à sessão |
| `distributed.inc` | Valida o pool, seleciona workers e recupera tickets após confirmação externa |
| `publication.inc` | Caminhos temporários, cópias de recuperação e cache local |
| `store.inc`, `tree_store.inc`, `shared.inc` | CAS, inventário de árvores, importação, quarentena de conflitos e publicação compartilhada |
| `wire.inc`, `history.inc` | Leitura limitada, dicionário ordenado, inventário tipado e publicação do checkpoint por substituição |
| `certificate.inc` | Leitura, gravação e vínculo do certificado ao escopo da sessão |
| `diagnostics.inc`, `report.inc` | Comparação de componentes da ação, encadeamento de causas, proveniência e saída JSON da CLI |
| `session.inc` | Lock, consulta, execução, aceitação, verificação e commit |
| `native.inc`, `project.inc`, `depfile.inc`, `msvc.inc`, `cli.inc` | Tradução de alvos e do projeto C, leitura de dependências e CLI opcional |

`SF_Context` referencia configuração, grafo e histórico somente para leitura. `SF_ObsEpoch` guarda a observação inicial E0. A execução guarda os produtos e descobertas novas em uma camada separada. O consumidor calcula sua ação com a projeção escolhida para cada entrada já disponível. Uma nova época E1 relê entradas, ferramentas e produtos, e recalcula as ações. Aceitação exige evidências completas, contexto estável e confirmações de término. Um erro anterior ao commit inicia uma tentativa de restauração em ordem topológica inversa.

`SF_Policy` separa descoberta, identidade da toolchain, tipo de publicação e execução. As políticas são dados por tarefa. Os observadores, opções e métricas da sessão não usam estado global mutável da biblioteca.

O histórico `SF3H` versão 2 é indexado por caminho de saída. Um dicionário de caminhos ordenado é numerado na mesma ordem em que é escrito. Cada produto conserva o digest do escopo correspondente ou zero quando não vinculado. Há um núcleo de evidências e inventário, uma extensão opcional de diagnóstico `SFD1` com até 1.000.000 de bytes e um checksum BLAKE2b-256 sobre o corpo. O limite padrão é 64 MiB. O checksum detecta danos acidentais. Estado e cache exigem um diretório confiável. Um histórico danificado é recusado antes de autorizar reuso ou limpeza. Para recuperar, preserve o diretório para diagnóstico e reconstrua em um workspace novo.

## Limites e premissas desta alpha

- A API pública, o histórico e o cache são novos. O formato de certificado `SF3C` é exclusivo da V3. Não há importador da V2. O protocolo genérico antigo, as provas Lean/CBMC e a matriz de otimizações da V2 não foram portados.
- A receita C suporta GCC/Clang, MSVC e clang-cl. Os dois drivers CL cobrem executáveis e bibliotecas estáticas. DLLs e produtos laterais requerem regras explícitas. A receita continua sem autorrecompilação e sem coleta automática de arquivos extras de cobertura.
- Por padrão, entradas e produtos são observados por conteúdo e bits de modo em POSIX. É obrigatório declarar os arquivos lidos, inclusive bibliotecas em `libraries`. Indique os diretórios de busca mutáveis em `includes` ou `roots`. Caminhos de trabalho devem ser relativos, canônicos, sem aliases ou links simbólicos e com caixa consistente. O nome de invocação de `CC` é preservado, inclusive quando ele é um link. Toolchain, SDK e dependências externas implícitas devem permanecer estáveis. Ajuste `toolchain.identity` para distinguir versões externas.
- Em projetos C, o conjunto de nomes de todas as raízes observadas participa da identidade de compilação. Assim, a criação de um header opcional é percebida inclusive com macros e comentários. Uma adição sem relação com o build também pode recompilar unidades. O motor relê em E1 os arquivos que exigem evidência de conteúdo.
- Por padrão todo o ambiente herdado participa da identidade. `environment` permite selecionar nomes se as demais variáveis forem irrelevantes. As ferramentas recebem `SOURCE_DATE_EPOCH=946684800` quando ausente. A chave compartilhada permite o reuso entre cópias compatíveis.
- O reparo local de arquivos exige histórico aceito e ação compatível. Para importação sem histórico, use o cache compartilhado com escopo explícito.
- O lock coordena processos com o mesmo estado. Sessões em threads diferentes exigem workspaces disjuntos. A publicação de arquivos usa substituições individuais. A restauração após erro é uma tentativa, sem transação global em queda de energia, interrupção abrupta ou falta de memória. Falha de alocação encerra o processo. `clean` recusa produtos modificados.
- A execução via SSH exige workspace compartilhado coerente, hosts confiáveis e equivalência de ferramentas e ambiente garantida pelo operador. O pool permite uma montagem POSIX alternativa. Se restar um ticket em `pending/`, o motor bloqueia o estado. Confirme externamente a impossibilidade de novas escritas antes de usar `recover`. O teste com OpenSSH real usa loopback em Linux.

## Compatibilidade dos adaptadores

- O adaptador usa `ar rcs` por padrão. `SF_AR_AUTO` e `SF_AR_PORTABLE` preservam essa opção. Se a sua ferramenta oferece o modificador `D`, escolha `.archive_mode = SF_AR_DETERMINISTIC` para solicitar `rcsD` explicitamente. O determinismo padrão de `rcs` depende do arquivador.
- Os argumentos enviados ao compilador mantêm a grafia original. O adaptador normaliza a barra final para a observação, reconhece `-I-` como opção e aceita raízes absolutas ou diretórios irmãos canônicos. Raízes externas observadas devem ser disjuntas do workspace e do cache e não conter links simbólicos. Quando `-I..`, `-I.` ou outra raiz inclui o próprio workspace, a unidade recebe `policy.always_run`. Nesse caso, cada build compila a unidade sem reuso ou publicação compartilhada e o link ainda pode ser reutilizado. Essa escolha evita varrer estado e saídas como entradas.
- O leitor de depfiles aceita espaços e `#` escapados, `\\` e `\:`. No POSIX, dois-pontos e barra invertida podem fazer parte do nome. No Windows, os separadores são normalizados para `/` e a unidade é preservada.
- A execução por SSH exige um shell remoto compatível com a sintaxe POSIX. O adaptador recusa um nome de executável remoto iniciado por hífen. Para um arquivo local ao diretório remoto, use um caminho explícito como `./-tool`. Falhas na descoberta identificam a ferramenta ou o cliente SSH correspondente.

## Desenvolvimento e validação

O [GitHub Actions](GUIA-ACTIONS.md) testa a V3 em Linux, Windows e macOS a cada push na `main` e em pull requests para ela. O guia mostra como rodar uma plataforma isolada, a verificação formal ou o teste de escala.

### Contratos formais e equivalência

A [matriz de equivalência](tests/formal/README.md) separa provas sobre o modelo, verificação simbólica do C, comparações finitas e obrigações abertas. O Lean demonstra quando reuso e execução limpa produzem o mesmo estado para uma sequência finita de tarefas. A suíte compara 49.368 casos em 20 famílias, incluindo builds incrementais, limpos e restaurados em diretórios independentes. O CBMC verifica o núcleo com duas saídas, a escolha entre três workers e a codificação de campos de 32 bits em buffer.

### Ambiente local no Windows

Use Python 3.9+ e GCC/MinGW no `PATH`. A V3 usa cópias portáteis do Lean 4.37.1 (com Lake) e do CBMC 6.11.0 em `toolchains/`. Essa pasta fica fora do Git. Em um clone novo, copie as ferramentas da V2 uma vez, a partir da raiz da V3.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\setup-toolchains.ps1
```

Por padrão, o script procura `..\SFBuildv2\toolchains`. Para usar outra origem, passe `-Source 'D:\caminho\toolchains'`. Depois da cópia, os comandos abaixo funcionam sem a V2.

```powershell
# Versões e testes rápidos do Lean e CBMC
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\check-tools.ps1

# Header, modelo Lean, CBMC e teste C do núcleo
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\run-formal-suite.ps1

# Inclui as etapas anteriores e os testes nativos do Windows
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\run-full-suite.ps1
```

Os scripts ativam as ferramentas automaticamente. Para uso interativo, rode `. .\tools\env.ps1` no PowerShell com execução de scripts habilitada ou `call tools\env.cmd` no CMD. A ativação define `SFBUILDV3_ROOT`, `LEAN_HOME`, `CBMC_HOME` e prioriza os dois diretórios `bin` no `PATH` da sessão.

- A suíte formal compila [Kernel.lean](tests/formal/Kernel.lean), [Laws.lean](tests/formal/Laws.lean) e [Composition.lean](tests/formal/Composition.lean), compara os casos com o [header distribuído](dist/sf_build_v3.h) e executa o [CBMC](tests/cbmc/check_core.py). O [teste C independente](tests/v3/kernel.c) percorre as 32.768 combinações do núcleo.
- A suíte completa usa diretórios temporários para testar a substituição de arquivos abertos no Win32 e o exemplo `hello` com GCC, incluindo reuso, `verify` e `clean`. Testa também clang-cl com `llvm-lib` e `lld-link`, e MSVC com `cl`, `lib` e `link`, quando disponíveis. Para MSVC, use um terminal de desenvolvimento x64.

### Suíte POSIX

```sh
python3 tools/amalgamate.py --check
python3 tests/run.py --rounds 100 --scale
python3 tests/run.py --sanitize --rounds 32
```

O gerador usa apenas a biblioteca padrão do Python. Depois de alterar `src/`, rode `python3 tools/amalgamate.py`. A suíte foi executada em Linux x86-64 e usa Python 3.9+, GCC, GNU ar, Bash e ferramentas POSIX. Ela cria diretórios temporários. Os logs desta entrega estão em `validation/`. A rodada com ASan e UBSan usou `ASAN_OPTIONS=detect_leaks=0`. O teste de escala executa 1.500 tarefas com 1.024 dependências cada e inclui duas repetições sem mudanças. `tests/alpha3.c` e `tests/run.py` cobrem o cache compartilhado, seis escritores concorrentes, alteração de headers, danos nos registros, conflitos e restauração. O teste usou diretórios distintos e uma réplica do cache no mesmo host Linux. `tests/alpha2.c` cobre reparo parcial, falhas de publicação, mudanças detectadas em E1, projeções, limpeza e o uso conjunto de gerador, biblioteca estática, biblioteca compartilhada e executável.

A [validação da Alpha 6](ALPHA6.md#validação) inclui certificados sem histórico, detecção de alterações, leitura de registros malformados, proveniência local, por SSH e pelo cache, além de compatibilidade com a Alpha 5 nos dois sentidos. O teste de escala também salva e recarrega o certificado e remove uma dependência para verificar a invalidação. A [suíte da Alpha 5](ALPHA5.md#como-repetir-os-testes) cobre o pool, recuperação, OpenSSH, a geração de PE x64 com Clang em modo CL e amostras de dependências do MSVC.

O pacote inclui `tests/alpha4.c`, dois cenários simulados de `kevent` e um teste nativo para Windows em `tests/win32.c`. A compilação cruzada gerou objetos para Windows x86-64 e macOS ARM64 usando Zig 0.14.1. Esses objetos não foram executados. No Linux, os testes das Alphas 4, 5 e 6 também rodaram com musl e `SF_BUILD_NO_PROCFS` para exercitar a leitura da máscara via processo filho. A suíte com `zig cc` compilou a receita e os testes da API em Linux, mantendo GCC como compilador dos projetos de referência.

## Origem

Foram adaptadas rotinas de plataforma, processos, espera, cópia, hashing, I/O binário, escaping JSON, SSH e parsing de depfiles do [SFBuildv2 em 1d90ad9](https://github.com/Pedra-Filosofal/SFBuildv2/commit/1d90ad91ddd62558a9634c6c0478007527934c6e). O motor da V3 é independente. O gerador não lê nenhum arquivo da V2.
