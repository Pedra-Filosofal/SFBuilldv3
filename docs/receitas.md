# Receitas e execução

Execute os exemplos a partir da raiz do repositório. Veja também os [comandos da CLI](../README.md#comandos) e a [configuração de cache](cache.md).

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
- `cc`, `linker`, `archiver`, `toolchain.identity` e `execution` são definidos por alvo. Em modo GNU, use um driver compatível com GCC como `linker`. Para MSVC e clang-cl, configure o linker no estilo de `link.exe` e selecione `SF_DRIVER_MSVC` ou `SF_DRIVER_CLANG_CL` em `toolchain.driver`. `libraries` contém caminhos de arquivos na ordem de ligação. Os argumentos e caminhos para localizar bibliotecas compartilhadas em tempo de execução ficam a cargo da receita.
- `sf_native_visit` expõe as declarações traduzidas para inspeção durante o callback. Os ponteiros temporários expiram no retorno. Use `.mode = SF_CLEAN` em `sf_native_build` para limpar o inventário inteiro. A CLI `sf_project_main` continua dedicada ao projeto C por diretório.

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
