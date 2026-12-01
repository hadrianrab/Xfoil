# Xfoil 0.7.5

## Fluxo no Switch

1. Copie a pasta `switch` do ZIP de teste para a raiz do microSD.
2. Abra o Xfoil no Homebrew Menu. Use o catálogo já configurado, carregue a lista e abra os detalhes de um jogo.
3. Nos detalhes, use **X** para incluir o update quando disponível. **ZR** alterna entre microSD e memória interna. **A** baixa a seleção após conferir o espaço. Você também pode alterar o destino depois do download. A tela mostra o espaço livre nos dois destinos. **A** inicia a instalação. **B** cancela durante a cópia. Quando há mais de uma versão identificada, o Xfoil oferece a mais recente. Ele consulta o console para evitar baixar ou reinstalar conteúdo já presente.
4. Para remover um jogo, abra **ZL → Instalados**, navegue com ↑/↓ e confira nome e ID. Pressione **A** para abrir a confirmação e **X** para confirmar. A ação remove o título inteiro, incluindo updates e DLCs, por `nsDeleteApplicationCompletely`.

O instalador chama os serviços do console diretamente. O download continua usando as URLs, checksums e retomada HTTP do catálogo. Após instalação bem-sucedida, o Xfoil tenta apagar os arquivos baixados. Se a instalação do update falhar, a base já instalada permanece e os downloads ficam disponíveis para nova tentativa.

O HUD mostra o nome do jogo durante o download e a instalação. A barra de instalação acompanha a cópia do conteúdo. O HUD indica separadamente as etapas de validação de metadados e de registro no console.

Antes de transferir, o Xfoil verifica o espaço temporário no microSD e o espaço estimado no destino, descontando downloads locais e parciais reaproveitáveis. Se o destino for o microSD, a verificação conta o arquivo temporário e o conteúdo instalado juntos. Antes de instalar, o app confere os tamanhos reais dos NCAs, inclusive o tamanho expandido do NSZ.

## Implementação

- **NSP** entra por PFS0. **XCI** entra pela partição HFS0 `secure`. **NSZ** entra por PFS0 e reconstrói NCAs a partir de NCZ sólido ou em blocos com Zstandard e os parâmetros de AES-CTR contidos no próprio pacote.
- **NCM** reserva espaço e registra conteúdo e metadados. **FS** abre o CNMT. **ES** importa tickets incluídos. **NS** registra o título no menu HOME e executa a remoção explícita. O instalador usa o sistema para validar permissões e abrir o conteúdo. A aplicação não solicita arquivos de chaves.
- Os limites do decodificador são janela Zstandard de 128 MiB e bloco NCZ de até 16 MiB. O fluxo instala conteúdo que pertence a um único jogo por pacote. Arquivos de download acima de 4 GiB usam arquivo de concatenação do filesystem do Switch.
- Em falhas tratadas, o código tenta reverter os metadados e NCAs recém-registrados. Um ticket já aceito pelo sistema pode permanecer. Uma interrupção abrupta do console pode deixar dados parciais.
- Referências para a interface IPC e o formato NCZ. [Awoo Installer](https://github.com/Huntereb/Awoo-Installer/tree/28364422c35efbf0c0ddff196458a6f49b8dff44/source/nx/ipc) e [NSZ](https://github.com/nicoboss/nsz/tree/9223a3ad2d1a2c9cd5501ad45c5f49f78f8cec6b/nsz).

## Build e validação

Para compilar, use devkitPro com `switch-dev`, `switch-curl`, `switch-zlib` e `switch-libzstd`. Configure `DEVKITPRO` e execute `make` no diretório do fonte. A build produz `xfoil.nro`.

Os testes de PC rodam com `sh tests/run.sh` e exigem GCC, Zstandard e OpenSSL. Passaram 50 verificações de formato, 63 verificações do instalador com serviços simulados e quatro cenários NCZ cobrindo os modos sólido e em blocos, AES-CTR e truncamento.

No Switch físico, ainda é necessário verificar instalação e abertura no menu HOME de um NSP, um XCI e um NSZ, a ordem base/update, a recuperação após cancelamento, o fluxo FAT32 acima de 4 GiB e a desinstalação com preservação de saves. O Xfoil preserva os cabeçalhos NCA. A aceitação de NCAs marcados para cartucho em XCI depende do firmware e precisa de teste real. Para a primeira validação, use o destino microSD e títulos de teste pequenos.

Loja privada: selecione uma fonte HTTPS e pressione X para configurar a URL que termina em /api/catalog. Use Y para entrar com a conta da loja. A sessão fica em memória e o app guarda a URL da fonte.

Catálogo local: coloque o índice e as listas em switch/xfoil/catalogos. Y carrega toda a biblioteca, − busca em todas as listas e esquerda/direita troca de página. O app aceita a organização antiga na raiz de switch/xfoil.

Quando há update vinculado, a opção padrão é Base + update. X alterna para Só a base. O destino interno aparece como emuNAND/NAND.

Nos detalhes, use cima/baixo para escolher Base, Update ou DLCs e X para marcar ou desmarcar. As opções disponíveis vêm marcadas.

Fila: use L no catálogo para marcar jogos e ZR para iniciar. A fila usa o destino selecionado e inclui base, update e DLCs disponíveis. B pausa. Falhas ficam marcadas para nova tentativa e os próximos jogos continuam.

No catálogo, L marca ou desmarca jogos para a fila e o botão de menos (-) abre a busca.

Durante downloads e ao processar a fila, o Xfoil solicita ao sistema que mantenha o console ativo e restaura a suspensão automática ao terminar. A fila tem um painel lateral com estados e um resumo navegável ao final.

A seleção de conteúdo é vertical. O Xfoil exibe o progresso da conferência dos arquivos e do checksum. A fila processa um pacote por vez e grava falhas da execução em switch/xfoil/diagnostico-fila.txt.

Corrige a leitura de NSZ cuja tabela NCZ ultrapassa 64 seções. Os testes de PC cobrem 704 seções em modo sólido e 1024 no modo em blocos.

Updates com fragmentos delta opcionais omitidos podem ser instalados quando todos os NCAs obrigatórios estiverem disponíveis. Se faltar um NCA obrigatório, o Xfoil informa seu ID.
