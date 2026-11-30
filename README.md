# Xfoil 0.5.2

Homebrew para Nintendo Switch com interface escura e destaque amarelo.
O catálogo pode vir de uma URL HTTPS ou de listas locais paginadas.

Extraia a pasta `switch` do ZIP na raiz do microSD e abra Xfoil pelo
Homebrew Menu. Para o catálogo local, coloque `catalogo-index.json` e os
arquivos JSON referenciados no índice em `switch/xfoil/`. Pressione Y
para juntar todas as listas em uma só; a busca L consulta todos os jogos.
R alterna entre o catálogo local unificado e os servidores configurados.
Segure para cima ou para baixo para percorrer os resultados continuamente.

O índice local usa o formato `{"catalogs":[{"title":"Lista 1",
"file":"lista-local-001.json"}]}`. Cada lista contém um array `files`.
Os itens usam `title`, `file`, `url`, `size` e exatamente um checksum:
`sha256` ou `md5`. `game` e `game_requirement` são opcionais. As URLs
precisam usar HTTPS.

Na tela de detalhes, A baixa e confere o tamanho e o checksum; B cancela
e guarda o parcial. A lista mostra o tamanho real em unidades decimais (MB/GB), conforme o catálogo. Em detalhes, o título e o nome do arquivo distinguem jogo completo, atualização e DLC; por exemplo, o item de Breath of the Wild com “UPDATE 1.6” é o arquivo da atualização, não o jogo base.
Durante o download, a tela mostra percentual, bytes baixados, bytes restantes, velocidade e tempo estimado.

O download pode ser retomado quando o servidor aceita
HTTP Range. Os arquivos completos ficam em `switch/xfoil/downloads`. Parciais
sem atividade são removidos após 24 horas na próxima abertura do app. O prazo
usa o horário do arquivo no microSD e continua valendo após atualizar o Xfoil.
Links do Google Drive precisam estar compartilhados para qualquer pessoa
com o link. A confirmação de download de arquivos grandes é tratada pelo
Xfoil e não usa uma senha configurada no aplicativo.

Em um NSP ou XCI conferido, A abre o DBI se ele estiver no cartão e o
Homebrew Menu aceitar o encaminhamento. No DBI, use Browse SD Card e
navegue até `switch/xfoil/downloads` para selecionar e confirmar a
instalação. O Xfoil encaminha ao DBI; a seleção final continua no DBI.

Depois de encaminhar um NSP ou XCI ao DBI, o Xfoil agenda a limpeza daquele
arquivo. Ao abrir o Xfoil novamente, ele remove o download após conferir
que o arquivo ainda é o mesmo que foi encaminhado.
