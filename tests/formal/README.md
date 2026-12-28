# Equivalência entre Lean e SFBuild V3

Esta investigação segue a *Fatoração Semântica e sua aplicação à investigação de arquitetura*, em especial as seções 2, 6, 7, 12 e 13. O ponto de partida é uma pergunta observável. Uma representação é suficiente para a pergunta quando duas entradas com a mesma representação sempre produzem a mesma resposta.

## Escopo e critério

A unidade de contagem é cada uma das 13 responsabilidades da [tabela de arquitetura](../../README.md#decisões-da-arquitetura) anterior a esta etapa, no commit `069a3ed`. A meta de 70% requer pelo menos 10 áreas com um contrato demonstrado em Lean e uma comparação executável desse contrato com a implementação C. **12 de 13 áreas (92,3%)** têm pelo menos um contrato assim. Todas têm o mesmo peso. A medida não estima a fração de linhas, funções ou comportamentos provados.

| Área | Lei em Lean | Observação no C e domínio da comparação |
|---|---|---|
| API e núcleo | `kernel_fibers`, `admission_iff`, `factor_two` | `kernel` · 32.768 combinações de evidência, término, confirmação e contexto. Resultado e motivo de `sf_decide` e `sf_accept`. CBMC verifica também os bytes simbólicos. |
| Grafo | `reach_exact`, `reach_mono` | `graph` · 512 matrizes de adjacência × 8 seleções de alvos, inclusive laços. Compara rejeição de ciclos e conjunto demandado. Valida a ordem topológica por aresta, sem impor desempate. |
| Observação | `exists_fiber`, `content_fiber`, `stamp_normalization` | `projection` · 512 casos das quatro projeções, entrada gerada ou externa, modo local ou de comparação, disponibilidade, conteúdo, valor e metadados. A descoberta repete a entrada declarada. |
| Execução e escalonamento | `reuse_barrier` | `plan` · 8 DAGs em ordem crescente × 8 seleções × 8 máscaras de produtos ausentes. Compara o fecho dos bloqueios com a fila real de `sfz_execute` em `SF_PLAN`, incluindo proveniência e causa raiz. |
| Processos e SSH | `retain_iff`, `pinned_admissible` | `release` · 16 combinações de ticket, saída temporária e depfile. `host` · 256 combinações de nome, identidade e executável. Valida a admissão sem abrir uma conexão. |
| Distribuição | `pick_sound` | `worker` · 392 estados de dois workers, 1 a 4 slots por worker, todas as ocupações válidas e ambos os desempates. |
| Publicação | `rollback_pair`, `publish_pair` | `publication` · 32 combinações de presença anterior, instalação e confirmação, com dois arquivos reais. Compara o conteúdo final ou a ausência de cada um. |
| Cache compartilhado | `imported_requires_both`, `no_export`, `bound_scope` | `cache` · 512 combinações de elegibilidade, recibo, leitura e igualdade das chaves em E1, incluindo estados sintéticos. `scope` · 9 pares de escopos. |
| Persistência | `merge_assoc`, `retained` | `history` · 64 combinações de inventário anterior e atualização parcial para três nomes fora de ordem. Grava e relê SF3H, verifica tipos, escopos e referências repetidas. |
| Certificados | `claims_exact` | `claim` · 128 formas de vínculo, cardinalidade, descoberta e tipos de duas saídas. A família `session` também emite, salva, carrega e confere SF3C após remover o histórico. |
| Diagnóstico | `group_repair` | `diagnosis` · 25 pares de resultados. Compara motivo do grupo e caminho do produto danificado com `sfz_describe`. |
| Sessão | `clean_preserves`, `commit_sound` | `clean` · 9 pares de arquivos ausentes, íntegros ou modificados. `session` · 32 execuções com duas saídas, mudanças em E1, cancelamento e ticket antes do commit. |
| Adaptadores nativos, depfiles, MSVC e CLI | Aberta | Os testes funcionais continuam na CI. Falta demonstrar a tradução das declarações e a equivalência dos parsers. |

## Como a evidência é produzida

1. [Kernel.lean](Kernel.lean) e [Laws.lean](Laws.lean) provam leis sobre modelos. Por exemplo, `failure_append` permite combinar verificações de listas de tamanho arbitrário preservando a primeira falha. `reach_exact` relaciona a busca limitada com uma caminhada de até `k + 1` arestas. Para três nós bastam três arestas para testemunhar um ciclo.
2. [Vectors.lean](Vectors.lean) avalia os modelos. [verify_v3.py](../../tools/verify_v3.py) verifica famílias, índices, unicidade e contagens. Envia somente a família e o índice ao [executável C](conformance.c), compilado contra o header distribuído. Cada caso usa uma codificação própria de campos inteiros. A comparação é exata, linha a linha. O programa C também verifica invariantes internos por asserções.
3. No núcleo, o residual tem seis bits por produto. Representa completude e presença dos dois lados, diferença de ação e diferença de produto. Outros três bits representam conclusão, confirmação e mudança do contexto. Os digests são valores opacos. `normalize` justifica a redução a representantes de igualdade no modelo. A tabela de 64 decisões, 64 falhas e 8 condições globais é extraída das respostas Lean usando `factor_two`.
4. O [harness do CBMC](../cbmc/core_harness.c) aplica a tabela ao código de `src/core.inc` para duas saídas, ponteiros válidos e digests simbólicos de 32 bytes. O limite de 33 iterações inclui a saída dos laços e as asserções de desenrolamento ficam habilitadas. Os tipos básicos e `memcmp` são modelados para dispensar os headers do sistema. A execução avulsa de `check_core.py` sem tabela faz apenas as verificações independentes originais.

As provas gerais valem para os modelos. Fora da verificação simbólica do núcleo, a ponte para C estabelece concordância nos domínios enumerados. As demais entradas permanecem abertas. O gerador, a codificação, os compiladores, a semântica das ferramentas e a correspondência entre os tipos modelados e a ABI fazem parte das hipóteses.

## Resultados que mudaram a implementação

- Em `diagnosis 19` e `diagnosis 23`, uma saída estava ausente e a outra alterada. O diagnóstico combinava o caminho da primeira com o motivo da segunda. O motor preserva agora a primeira divergência reparável. Uma incompatibilidade posterior de ação ou histórico ainda impede o reparo do grupo.
- Em `host 66` e `host 67`, a declaração de um executor fixo aceitava respectivamente `-` e um espaço como host. O executor os recusava. A declaração passou a usar o mesmo predicado do transporte.
- A lei `scope_counterexample` mostra por que o escopo sem vínculo não serve como ponte transitiva. Os escopos 1 e 2 são individualmente compatíveis com 0, mas incompatíveis entre si. Cada reuso deve avaliar o par efetivo.

## Reprodução

Execute na raiz do repositório. O diretório de trabalho dos casos e as tabelas são temporários.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\run-formal-suite.ps1
```

Em Linux, com Lean 4.37.1, CBMC 6.11.0 e GCC disponíveis no PATH, execute `python3 tools/verify_v3.py`. No GitHub Actions, escolha `formal` no workflow SFBuild V3. Uma divergência imprime os primeiros contraexemplos com família, índice e valores de cada lado.

## Obrigações abertas

- Estender a ponte simbólica a cardinalidades arbitrárias, grafos maiores e escalonamento concorrente. Os casos de planejamento usam épocas sintéticas. A execução de processos reais na família `session` usa um produtor de dois arquivos.
- Verificar os efeitos de falhas de I/O durante o próprio rollback, quedas de energia, remoção de árvores e disputas entre escritores no cache. A lei de restauração pressupõe sucesso das operações de recuperação.
- Investigar gramáticas de depfiles e JSON, limites dos leitores binários, aliases de caminhos entre plataformas, entrega de sinais, espera e falhas de transporte. Estes são candidatos para a etapa de fuzzing, sanitizers e injeção de falhas.
