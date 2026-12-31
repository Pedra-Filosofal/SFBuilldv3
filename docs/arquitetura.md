# Arquitetura

Os módulos em [src/](../src/) formam o [header distribuído](../dist/sf_build_v3.h). A ordem de inclusão está no [gerador](../tools/amalgamate.py).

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
| `builder.inc` | Declarações na arena, referências estáveis e ordenação das bibliotecas para formar um `SF_Native` |
| `native.inc`, `project.inc`, `depfile.inc`, `msvc.inc` | Tradução de alvos e do projeto C e leitura de dependências |
| `cli.inc`, `cli_model.inc`, `terminal.inc`, `cli_tools.inc`, `recipe.inc` | CLI opcional, apresentação, comandos auxiliares e atualização do executável da receita |

`SF_Context` referencia configuração, grafo e histórico somente para leitura. `SF_ObsEpoch` guarda a observação inicial E0. A execução guarda os produtos e descobertas novas em uma camada separada. O consumidor calcula sua ação com a projeção escolhida para cada entrada já disponível. Uma nova época E1 relê entradas, ferramentas e produtos, e recalcula as ações. Aceitação exige evidências completas, contexto estável e confirmações de término. Um erro anterior ao commit inicia uma tentativa de restauração em ordem topológica inversa.

`SF_Policy` separa descoberta, identidade da toolchain, tipo de publicação e execução. As políticas são dados por tarefa. Os observadores, opções e métricas da sessão não usam estado global mutável da biblioteca.

Com `SF_Request.fast`, o motor preserva E0, descoberta de dependências, lock, validação das saídas temporárias, confirmação remota, cancelamento e restauração em caso de erro. Dispensa a coleta de estabilidade física das raízes de busca e a rodada E1. Uma execução rápida marca todas as saídas da tarefa como provisórias e descarta os detalhes de diagnóstico da execução anterior. O reuso preserva a marca de cada produto. Assim, um commit parcial mantém a distinção entre as execuções mesmo quando há tarefas fora da demanda.

O modo rápido não emite `SF_EV_ACCEPT`. O evento `SF_EV_COMMIT` informa `provisional`. O modo normal trata uma saída provisória como `SF_PROVISIONAL`, ignora suas descobertas anteriores e exige nova execução ou importação validada em E1. A emissão de certificados exige evidências aceitas para todo o grafo. A conferência de um certificado existente continua independente do histórico local.

O histórico `SF3H` é indexado por caminho de saída. Quando há produtos provisórios, a versão 3 grava um campo obrigatório de 32 bits por produto logo após o tipo (0 aceito, 1 provisório). Os demais históricos são gravados na versão 2. Leitores anteriores recusam a versão 3. A marca fica fora da extensão opcional de diagnóstico `SFD1` e o formato de certificado `SF3C` recusa registros provisórios.

Um dicionário de caminhos ordenado é numerado na mesma ordem em que é escrito. Cada produto conserva o digest do escopo correspondente ou zero quando não vinculado. Há um núcleo de evidências e inventário, até 1.000.000 de bytes de diagnóstico e um checksum BLAKE2b-256 sobre o corpo. O limite padrão é 64 MiB. O checksum detecta danos acidentais. Estado e cache exigem um diretório confiável. Um histórico danificado é recusado antes de autorizar reuso ou limpeza. Para recuperar, preserve o diretório para diagnóstico e reconstrua em um workspace novo.

## Limites e premissas

- A receita C suporta GCC/Clang, MSVC e clang-cl. Os dois drivers CL cobrem executáveis e bibliotecas estáticas. DLLs, produtos laterais e arquivos extras de cobertura requerem regras explícitas. A [autorrecompilação da receita](receitas.md#receita-do-projeto) é opcional e precede a execução do motor.
- Por padrão, entradas e produtos são observados por conteúdo e bits de modo em POSIX. É obrigatório declarar os arquivos lidos, inclusive bibliotecas em `libraries`. Indique os diretórios de busca mutáveis em `includes` ou `roots`. Caminhos de trabalho devem ser relativos, canônicos, sem aliases ou links simbólicos e com caixa consistente. No Windows, componentes terminados em ponto ou espaço e nomes de dispositivo reservados são recusados. O nome de invocação de `CC` é preservado, inclusive quando ele é um link. Toolchain, SDK e dependências externas implícitas devem permanecer estáveis. Ajuste `toolchain.identity` para distinguir versões externas.
- Em projetos C, o conjunto de nomes de todas as raízes observadas participa da identidade de compilação. Assim, a criação de um header opcional é percebida inclusive com macros e comentários. Uma adição sem relação com o build também pode recompilar unidades. O motor relê em E1 os arquivos que exigem evidência de conteúdo.
- Por padrão todo o ambiente herdado participa da identidade. `environment` permite selecionar nomes se as demais variáveis forem irrelevantes. As ferramentas recebem `SOURCE_DATE_EPOCH=946684800` quando ausente. A chave compartilhada permite o reuso entre cópias compatíveis.
- O reparo local de arquivos exige histórico aceito e ação compatível. Para importação sem histórico, use o cache compartilhado com escopo explícito.
- O lock coordena processos com o mesmo estado. Sessões em threads diferentes exigem workspaces disjuntos. A publicação de arquivos usa substituições individuais. A restauração após erro é uma tentativa, sem transação global em queda de energia, interrupção abrupta ou falta de memória. Falha de alocação encerra o processo. `clean` recusa produtos modificados.
- Antes da primeira instalação de produtos, o motor grava atomicamente `<estado>/inflight.sf3` com os produtos declarados. Se o processo morrer antes do primeiro commit, o diário permite que o próximo build reivindique e substitua esses produtos; ele é apagado após um build bem-sucedido. Sem o diário, um produto existente sem histórico continua sendo recusado. `clean` só prossegue quando todos os produtos reivindicados já constam do histórico. Arquivos `.sf-tmp.*` deixados por uma interrupção são ignorados, mas não removidos automaticamente.
- A execução via SSH exige workspace compartilhado coerente, hosts confiáveis e equivalência de ferramentas e ambiente garantida pelo operador. O pool permite uma montagem POSIX alternativa. Se restar um ticket em `pending/`, o motor bloqueia o estado. Confirme externamente a impossibilidade de novas escritas antes de usar `recover`. O teste com OpenSSH real usa loopback em Linux.

Os [contratos formais](../tests/formal/README.md) registram as hipóteses e os limites verificados em cada área.
