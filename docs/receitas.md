# Receitas e execução

Execute os exemplos a partir da raiz do repositório. Veja também os [comandos da CLI](../README.md#comandos) e a [configuração de cache](cache.md).

## Uma CLI para três APIs

Defina `SF_BUILD_CLI` na unidade de implementação. Escolha a entrada conforme a forma de declarar o projeto.

| Caso | Entrada da CLI | API sem CLI |
|---|---|---|
| Um programa a partir de uma árvore de fontes | `sf_project_main(argc, argv, app)` | `sf_project(app, pedido)` |
| Vários alvos declarados passo a passo | `sf_builder_main(argc, argv, &b)` | `sf_builder_build(&b, pedido)` |
| Arrays de unidades, alvos, geradores e tarefas | `sf_native_main(argc, argv, &projeto)` | `sf_native_build(&projeto, pedido)` |

As três entradas usam os mesmos comandos, perfis, diagnósticos, cache e opções de execução. A receita, os testes e o estado podem ser declarados no tipo usado como entrada. No adaptador nativo, dê um `.name` a cada alvo que quiser selecionar por nome. O caminho de saída continua válido. `targets -v` mostra o mapeamento. Use `--` para selecionar um alvo cujo nome seja também um comando, por exemplo `./build -- test`.

Com um único executável, `./build run` e o argumento `{app}` em um teste são suficientes. Com vários, use `./build run editor -- arquivo.txt` e `{app:editor}`. A CLI monta o fechamento das dependências dos programas selecionados. Um teste externo sem referência a um programa solicita o projeto inteiro. `compdb` inclui as unidades C nativas e `targets` lista inclusive as saídas secundárias de geradores.

### Declarações incrementais

Inicie `SF_Builder b = {0}` e mantenha o builder no mesmo endereço. Os ponteiros `SF_Target *` permanecem válidos enquanto o builder existir. Os helpers copiam os nomes, argumentos, caminhos e flags. Campos fornecidos diretamente, como `b.tasks`, `b.roots` e `b.toolchain`, são emprestados.

- `sf_library`, `sf_shared_library` e `sf_executable` recebem nomes únicos, sem diretórios. As saídas ficam em `bin/`. Use `sf_target_output` para mudar um caminho. Bibliotecas compartilhadas seguem os limites do driver nativo.
- `sf_sources_add(t, "src")` descobre arquivos C recursivamente em cada rodada, inclusive em `watch`. Em `SF_NativeTarget`, use `.source_dirs = SF_ARGS("src")`. As pastas entram nas raízes observadas. Para arquivos avulsos, use `sf_source` e declare as árvores mutáveis em `b.roots`. Use `sf_unit` para fornecer flags, objeto ou entradas geradas por unidade. Evite incluir a mesma fonte duas vezes no alvo.
- `sf_include`, `sf_flags` e `sf_link_flags` configuram cada alvo. `sf_link(app, lib)` cria uma dependência entre alvos do mesmo builder. Bibliotecas estáticas propagam os requisitos de link ao consumidor final. Se duas bibliotecas dependem da mesma terceira, ela entra uma vez, depois das consumidoras. Ciclos são recusados.
- `sf_test(&b, "smoke", app)` executa o programa sem argumentos. Use `sf_test_args(&b, "version", app, SF_ARGS("--version"))` para fornecer argumentos.
- `sf_builder_main` consome o builder e o libera ao retornar, inclusive em erro. Na API sem CLI, `sf_builder_build` preserva as declarações. É possível acrescentar alvos ou fontes e chamar de novo. Finalize com `sf_builder_free(&b)`. O histórico incremental pertence ao diretório de estado.

O estado padrão do builder é `.sf-v3/native`. Para `SF_Native`, defina `.state`. Fora do perfil padrão, os dois adaptadores usam `<estado>.<perfil>` para o histórico e `<estado>.<perfil>.out/` para os produtos. Isso inclui objetos explícitos e arquivos gerados. A CLI ajusta entradas declaradas e argumentos inteiros que correspondam a esses produtos. Caminhos embutidos em flags ou em scripts precisam ser tratados pela receita. O adaptador `SF_Project` mantém seu esquema de sufixos.

## Receita do projeto

O comando `init` gera um exemplo com `SF_Project.recipe` e um teste de fumaça. Em uma receita própria, inclua o header com `SF_BUILD_IMPLEMENTATION` e `SF_BUILD_CLI` e adapte este trecho.

```c
int main(int argc, char **argv) {
    SF_Test checks[] = {
        {"smoke", SF_ARGS("{app}")},
        {"version", SF_ARGS("{app}", "--version")}
    };
    SF_Project app = {
        .name = "editor",
        .recipe = {.source = "build.c", .flags = SF_ARGS("-O2"),
                   .inputs = SF_ARGS("sf_build_v3.h")},
        SF_TESTS(checks)
    };
    return sf_project_main(argc, argv, app);
}
```

`./build editor --profile=debug` seleciona o executável do perfil. `./build test` substitui cada argumento inteiro `{app}` pelo caminho do programa e executa os testes na ordem de declaração, sem shell. O primeiro código de falha define o retorno, inclusive com `-k`. Em JSON, cada teste executado gera um evento `test` com nome e código.

Use nomes únicos. `./build test --list` lista os testes sem executar as tarefas do projeto. `./build test version` seleciona um teste e `./build test version smoke -k` seleciona os dois. A ordem de declaração prevalece e cada nome é executado uma vez. Um nome desconhecido gera erro de uso antes de compilar o aplicativo. Para um nome que começa com hífen, use `./build test -- -nome`.

Para descobrir o que mudou, rode `./build why editor`. Por exemplo, depois de editar um header já identificado pelo compilador, o terminal pode exibir o trecho abaixo.

```text
[sf3] src/main.c  Header changed  src/answer.h
[sf3] app  Waiting for src/main.c
[sf3] 1 pending, 1 waiting, 0 reusable
```

`why -v` mostra os nomes técnicos e as tarefas reutilizáveis. A opção `--json` conserva as coordenadas e os digests disponíveis para automação.

Em `SF_Native` e `SF_Builder`, o progresso e o `why` mostram o alvo entre colchetes. Assim, `CC   [cliente] src/io.c` e `CC   [servidor] src/io.c` identificam compilações distintas. Na ausência de nome, a CLI usa a saída do alvo. Se o caminho da fonte for ambíguo, a mensagem lista os objetos que você pode selecionar. Os eventos JSON e `provenance` mantêm o índice `task` e acrescentam `target` quando a tarefa pertence a um alvo. As explicações também trazem `producer_target` e `root_target` quando disponíveis.

Compile a receita uma vez e execute-a na própria pasta, em um projeto confiável. Definir `.recipe.source` permite à CLI recompilar e reiniciar o executável com os mesmos argumentos antes do comando, inclusive para consultas e entre rodadas de `watch`. Ajuda, `init`, `doctor` e `recover` continuam acessíveis sem essa etapa. Sem `.recipe.source`, a atualização é manual. A API `sf_project` ignora as opções da CLI.

- Declare todos os headers relevantes em `.recipe.inputs`. A CLI recompila quando a modificação (`mtime`) ou a alteração de metadados (`ctime`, `ChangeTime` no Windows) da fonte ou de uma entrada é posterior à modificação do executável. Isso detecta edições com `mtime` restaurado quando o sistema registra a alteração. Uma mudança de permissões também pode provocar recompilação. Recompile manualmente se nenhum dos horários avançar ou se trocar de compilador.
- A receita usa C11. Configure `.recipe.compiler`, `.recipe.driver` e `.recipe.flags` separadamente das opções do programa. O padrão usa a família GNU e a resolução de `CC`. Para CL, escolha `SF_DRIVER_MSVC` ou `SF_DRIVER_CLANG_CL` e configure o ambiente do SDK.
- A compilação usa um temporário sob o lock `.sf-v3/recipe.lock`. Se falhar, a CLI devolve erro e preserva o executável anterior. Em POSIX a troca usa `rename`. No Windows usa `ReplaceFileW`, que substitui a imagem em execução e mantém a anterior em `.sf-v3/recipe-backup/` como uma única operação; morrer antes ou depois da troca deixa um executável válido, e a próxima execução conclui a atualização se a receita ainda estiver mais nova. Se a compilação do temporário falhar antes da troca, o executável atual não é tocado.

Para usar clangd, rode `./build --compdb` no perfil desejado. O arquivo `compile_commands.json` acompanha a última configuração solicitada. A CLI guarda a impressão do conteúdo em `.sf-v3/compile_commands.digest` e recusa substituir um arquivo alheio ou editado. Mova o arquivo existente para outro nome se quiser que o SFBuild passe a gerenciá-lo. Use `./build compdb` para obter apenas o JSON em stdout.

## Arena para declarações dinâmicas

`SF_ARGS` é um literal composto com duração de bloco. Quando uma função auxiliar precisa devolver argumentos, use `SF_ARENA_ARGS` para copiar o vetor e as strings. O exemplo a seguir mantém as flags válidas até o retorno de `sf_project`.

```c
static const char *const *flags(SF_Arena *a) {
    char local[] = "-DLEVEL=2";
    return SF_ARENA_ARGS(a, "-Wall", local);
}

static SF_Report compile_app(void) {
    SF_Arena a = {0};
    SF_Project app = {.output = sf_arena_join(&a, "bin", "app"),
                      .flags = flags(&a)};
    SF_Report report = sf_project(app, (SF_Request){0});
    sf_arena_free(&a);
    return report;
}
```

Use `SF_ARRAY(&a, SF_Unit, n)` para alocar `n` unidades zeradas e informe a contagem explicitamente. `sf_arena_strdup` copia uma string e `sf_arena_args` copia um vetor terminado por NULL. Os endereços permanecem estáveis até desfazer as alocações ou chamar `sf_arena_free`, que libera tudo e permite reutilizar a arena. Evite copiar uma arena em uso ou liberar ponteiros individuais. Pedidos de tamanho zero devolvem NULL. Falta de memória e estouro de tamanho encerram o processo.

Para arrays C de tamanho conhecido, `SF_UNITS`, `SF_TARGETS`, `SF_CUSTOM_TASKS`, `SF_OUTPUTS`, `SF_PROJECTIONS` e `SF_TESTS` preenchem o ponteiro e a contagem no inicializador. Veja [o exemplo nativo](../examples/native/build.c). Esses atalhos exigem o array original.

`SF_Request.command` recebe `request.user`, o índice da tarefa e os argumentos expandidos antes do despacho. Os argumentos são emprestados durante a chamada e podem incluir segredos. Copie-os com `sf_arena_args` se precisar retê-los.

### Formatação e caminhos

```c
SF_Arena a = {0};
const char *source = sf_arena_fmt(&a, "src/%s.c", "parser.v2");
const char *dir = sf_arena_parent(&a, source);             // src
const char *stem = sf_arena_stem(&a, source);             // parser.v2
const char *ext = sf_path_extension(source);              // .c
const char *obj = sf_arena_replace_ext(&a, source, ".o"); // src/parser.v2.o
sf_arena_free(&a);
```

`sf_path_extension` devolve um ponteiro dentro do caminho original, com o ponto inicial ou uma string vazia se não houver extensão. Um nome como `.config` não tem extensão. `sf_arena_replace_ext` aceita uma extensão com ponto ou a string vazia para removê-la. Esses auxiliares tratam caminhos com `/` e não consultam o disco.

## Comandos e memória temporária

Monte argumentos condicionais com `sf_cmd_append`. Para acrescentar um vetor terminado por NULL, use `sf_cmd_extend`. O exemplo copia o comando pronto para outra arena antes de desfazer as alocações temporárias.

```c
static const char *const *compile_args(SF_Arena *dest, SF_Arena *scratch,
                                       const char *src, bool pic) {
    SF_ArenaMark mark = sf_arena_save(scratch);
    SF_Cmd cmd = {.arena = scratch};
    sf_cmd_append(&cmd, "cc", "-c", src, "-o", "{out}");
    if (pic)
        sf_cmd_append(&cmd, "-fPIC");
    const char *const *result = sf_arena_args(dest, cmd.argv);
    sf_arena_rewind(scratch, mark);
    return result;
}
```

Use arenas distintas para `dest` e `scratch`. Cada arena pertence a uma thread por vez. Consuma as marcas uma vez, da mais recente para a mais antiga. `sf_arena_rewind` retorna `false` para uma marca de outra arena, já consumida ou fora de ordem. A operação libera inclusive os blocos grandes criados após a marca. Ela invalida todos os ponteiros alocados desde então. Termine de consumir comandos e callbacks antes de voltar à marca.

`SF_Cmd` toma as strings emprestadas e mantém o terminador NULL. O vetor pode mudar de endereço ao crescer. Atribua `cmd.argv` à tarefa só depois do último acréscimo e preserve os argumentos até o retorno do motor. Para execução direta sem placeholders, use `SF_Command run = sf_cmd_command(&cmd)` e `sf_run(&run)`. Com `SF_Cmd cmd = {0}`, chame `sf_cmd_free(&cmd)` ao terminar. Com `.arena`, toda a memória do vetor pertence à arena.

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

Se um argumento inteiro de `argv` coincide com um produto de outra tarefa, inclua esse caminho em `inputs`. O motor valida a referência antes da execução em todos os perfis, inclusive para produtos secundários. A ordem das declarações é livre. Caminhos embutidos em flags ou scripts continuam sob responsabilidade da receita.

Se o mesmo texto aparecer como caminho e como dado literal, marque apenas a posição literal. Os índices começam em zero, seguem em ordem crescente e excluem os placeholders. Neste exemplo, o perfil ajusta o caminho em `argv[1]` e mantém o texto de `argv[3]`.

```c
SF_Task copiar = {
    .output = "result.txt",
    .inputs = SF_ARGS("piece.txt"),
    .argv = SF_ARGS("copiar", "piece.txt", "--label", "piece.txt", "{out}"),
    .literal_args = SF_LITERAL_ARGS(3)
};
```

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

Em caso de ciclo, o diagnóstico mostra uma cadeia fechada, por exemplo `core -> io -> core`. Cada seta aponta para uma dependência. O builder usa os nomes das bibliotecas e o grafo de tarefas usa a saída principal de cada tarefa.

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

### Biblioteca estática e executável

A [receita de biblioteca](../examples/library/build.c) usa GCC ou Clang e `ar`. O primeiro comando de build gera apenas a biblioteca. O segundo reutiliza a biblioteca e constrói o executável.

```sh
cd examples/library
cc -std=c11 -I../../dist build.c -o build
./build sum
./build run demo
./build test smoke
./build why demo
./build targets -v
./build clean
```

A mesma biblioteca também pode ser declarada com arrays em `SF_Native`. Ao omitir `SF_Unit.object`, o adaptador nativo gera `<estado>.obj/<saída do alvo>/<fonte>.o`. MSVC e clang-cl usam `.obj`. A fonte `src/sum.c` do exemplo vira `.sf-v3/library.obj/bin/libsum.a/src/sum.c.o`. O caminho completo distingue fontes com o mesmo nome em pastas diferentes e a mesma fonte em dois alvos. Para compilar a mesma fonte duas vezes dentro de um único alvo, indique objetos distintos. Caminhos explícitos continuam válidos.

```c
SF_Unit lib[] = {{.source = "src/sum.c"}};
SF_Unit app[] = {{.source = "src/main.c"}};
enum { SUM, DEMO };
SF_NativeTarget targets[] = {
    [SUM] = {.kind = SF_ARCHIVE, .output = "bin/libsum.a", SF_UNITS(lib)},
    [DEMO] = {.output = "bin/demo", SF_UNITS(app), .links = SF_LINKS(&targets[SUM])}
};
```

`SF_LINKS` recebe ponteiros para bibliotecas no mesmo array de alvos. Preserve o array no mesmo endereço até o fim da chamada. O adaptador passa os objetos, as bibliotecas referenciadas e os caminhos de `.libraries` ao linker nessa ordem. Declare as dependências diretas na ordem exigida pelo linker. Um arquivo estático (`SF_ARCHIVE`) recebe apenas objetos. O executável ou a biblioteca compartilhada que consome esses objetos é que declara as bibliotecas de link.

### Gerador de fontes

O exemplo `examples/native/build.c` usa o próprio executável da receita como gerador de dois arquivos. A API compila o C gerado, monta uma biblioteca estática e a liga ao aplicativo. Na raiz do pacote, em Linux com GCC e `ar`, rode os comandos abaixo.

```sh
cd examples/native
cc -std=c11 -O2 -I../../dist build.c -o build
./build
./build run app
./build why answer
./build test smoke --profile=debug
./build clean --profile=debug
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
- `cc`, `linker`, `archiver`, `toolchain.identity` e `execution` são definidos por alvo. Em modo GNU, use um driver compatível com GCC como `linker`. Para MSVC e clang-cl, configure o linker no estilo de `link.exe` e selecione `SF_DRIVER_MSVC` ou `SF_DRIVER_CLANG_CL` em `toolchain.driver`. `libraries` contém caminhos de arquivos na ordem de ligação. Os argumentos e caminhos para localizar bibliotecas compartilhadas em tempo de execução ficam a cargo da receita.
- `sf_native_visit` expõe as declarações traduzidas para inspeção durante o callback. Os ponteiros temporários expiram no retorno. Use `.mode = SF_CLEAN` em `sf_native_build` para limpar o inventário inteiro. Use `sf_native_main` para disponibilizar a CLI diretamente a partir dessa declaração.

## Compatibilidade dos adaptadores

- O adaptador usa `ar rcs` por padrão. `SF_AR_AUTO` e `SF_AR_PORTABLE` preservam essa opção. Se a sua ferramenta oferece o modificador `D`, escolha `.archive_mode = SF_AR_DETERMINISTIC` para solicitar `rcsD` explicitamente. O determinismo padrão de `rcs` depende do arquivador.
- Os argumentos enviados ao compilador mantêm a grafia original. O adaptador normaliza a barra final para a observação, reconhece `-I-` como opção e aceita raízes absolutas ou diretórios irmãos canônicos. Raízes externas observadas devem ser disjuntas do workspace e do cache e não conter links simbólicos. Quando `-I..`, `-I.` ou outra raiz inclui o próprio workspace, a unidade recebe `policy.always_run`. Nesse caso, cada build compila a unidade sem reuso ou publicação compartilhada e o link ainda pode ser reutilizado. Essa escolha evita varrer estado e saídas como entradas.
- O leitor de depfiles aceita espaços e `#` escapados, `\\` e `\:`. No POSIX, dois-pontos e barra invertida podem fazer parte do nome. No Windows, os separadores são normalizados para `/` e a unidade é preservada.
- A execução por SSH exige um shell remoto compatível com a sintaxe POSIX. O adaptador recusa um nome de executável remoto iniciado por hífen. Para um arquivo local ao diretório remoto, use um caminho explícito como `./-tool`. Falhas na descoberta identificam a ferramenta ou o cliente SSH correspondente.

## Diagnósticos na API C

Configure `SF_Request.observer` para receber as recusas de declaração. Em `SF_EV_ERROR` com `diagnostic == SF_DIAG_DECLARATION`, consulte `message`, `path` e `task`. O índice começa em zero. Antes da tradução de um alvo nativo, `task` vale `SIZE_MAX` e a mensagem identifica o campo da declaração. Copie os textos durante o callback se precisar consultá-los depois.

```text
projection_count expected 2 (one per input), got 1
argv[2] duplicate output placeholder for slot 0, expected exactly one
targets[0].units[0].object expected a canonical relative path, got ../obj
```

`SF_Event.total` informa quantas tarefas foram selecionadas na passagem atual. Vale zero antes da seleção e durante a limpeza. Para mostrar progresso, conte um evento `SF_EV_PLAN`, `SF_EV_START`, `SF_EV_REUSE` ou `SF_EV_RESTORE` por tarefa. `task` identifica a declaração e pode diferir da ordem de execução. Para explicar uma decisão de reuso ou recompilação, habilite `SF_Request.explain` e leia `SF_EV_EXPLAIN`.

## Recuperação remota

Cada worker precisa enxergar o mesmo diretório de trabalho e usar ferramentas e ambiente equivalentes. Use `--executor-id` para identificar o conjunto. Por exemplo, `./build distributed --worker=local,2 --worker=builder,4 --executor-id=dev` oferece dois slots locais e quatro via SSH.

Quando uma execução remota perde a confirmação de término, o motor bloqueia o estado para impedir novas escritas concorrentes. Execute `./build recover` para listar os tickets. Confirme no executor que o processo e seus descendentes terminaram e que nenhuma escrita futura é possível. Só então repita `./build recover` com um argumento `--confirm-stopped=CAMINHO_EXATO` por ticket, usando os caminhos informados. Se houver dúvida sobre algum ticket, mantenha o bloqueio.
