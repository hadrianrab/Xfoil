# Xfoil

Homebrew para Nintendo Switch com catálogo HTTPS ou local, busca, fila de downloads e verificação de arquivos.

**Versão atual: 0.7.5.** [Baixe a release mais recente](https://github.com/hadrianrab/Xfoil/releases/latest). Escolha o ZIP para Switch, extraia a pasta `switch` na raiz do microSD e abra o Xfoil pelo Homebrew Menu. A release também inclui o código-fonte e os checksums dos ZIPs.

## Catálogo e downloads

- **Loja privada:** copie um pacote de certificados confiável para `switch/xfoil/cacert.pem`. No Xfoil, pressione **X**, informe a URL HTTPS do catálogo terminada em `/api/catalog` e pressione **Y**. Entre com o usuário e a senha fornecidos pelo administrador da loja.
- **Catálogo local:** coloque `catalogo-index.json` e os JSON referenciados em `switch/xfoil/catalogos/`. **Y** carrega as listas, **−** busca na biblioteca, e as setas esquerda/direita trocam de página. **R** alterna entre catálogo local e servidores configurados. Consulte o [exemplo de índice](catalogo-index-exemplo.json) e o [exemplo de catálogo](catalogo-exemplo.json).
- **Fila e retomada:** use **L** para marcar ou desmarcar itens e **ZR** para iniciar a fila. O painel lateral mostra o resultado de cada item. **B** cancela a transferência ativa e preserva o parcial. A retomada depende do suporte a HTTP Range no servidor.

O catálogo usa um array `files`. Cada item precisa de `title`, `file`, `url`, `size` em bytes e um checksum (`sha256` ou `md5`). `game` e `game_requirement` são opcionais. Use `install_group` em comum e `install_role` com `base` ou `update` para vincular os itens. O Xfoil também reconhece pares pelo Title ID quando os nomes indicam base v0 e atualização.

Os downloads ficam em `switch/xfoil/downloads/`. Parciais sem atividade por 24 horas são limpos na próxima abertura. O aplicativo mostra o progresso da transferência e da verificação do checksum.

## Instalação pelo Xfoil

O instalador direto aceita NSP, XCI e NSZ compatíveis. Updates e DLCs exigem o jogo base instalado ou incluído no mesmo pacote. A versão 0.7.5 corrige a leitura de tabelas NCZ com mais de 64 seções e aceita updates sem fragmentos delta opcionais. Os testes locais passaram. Essas correções do instalador ainda precisam de validação no Switch físico.
