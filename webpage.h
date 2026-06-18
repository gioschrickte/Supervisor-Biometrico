// Pagina web da farmacia, servida pelo proprio ESP32.
// Ela fica guardada em PROGMEM (memoria de programa) para nao gastar RAM, e e
// enviada inteira quando alguem abre o IP da placa no navegador. A conversa com
// o ESP32 acontece por WebSocket: o site manda comandos (cadastrar, dispensar,
// girar disco...) e recebe de volta status, lista de pacientes e o log.
#pragma once

const char index_html[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="pt-BR">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>Farmacia Biometrica</title>
<style>
  /* Cores e fontes do tema, todas centralizadas aqui para facilitar ajuste. */
  :root{
    --bg:#0d100f; --panel:#14181a; --panel2:#1b2124;
    --line:#283034; --txt:#dfe6e4; --dim:#7f8c8a;
    --acc:#ffb000;            /* ambar de instrumento */
    --ok:#39d98a; --err:#ff5c5c; --busy:#ffb000; --blue:#5cc8ff;
    --mono:"SFMono-Regular",ui-monospace,"Cascadia Mono","Roboto Mono",Menlo,Consolas,monospace;
    --sans:ui-sans-serif,-apple-system,"Segoe UI",Roboto,sans-serif;
  }
  *{box-sizing:border-box}
  /* Fundo escuro com aquela textura de pontinhos. */
  body{
    margin:0;background:var(--bg);color:var(--txt);font-family:var(--sans);
    background-image:radial-gradient(circle at 1px 1px,#1b2124 1px,transparent 0);
    background-size:22px 22px;min-height:100vh;
  }
  .wrap{max-width:820px;margin:0 auto;padding:20px 16px 60px}
  header{display:flex;align-items:center;gap:12px;padding:8px 2px 18px;border-bottom:1px solid var(--line)}
  /* Bolinha de conexao: vermelha quando offline, verde quando o WebSocket conecta. */
  .dot{width:10px;height:10px;border-radius:50%;background:var(--err);box-shadow:0 0 10px currentColor;flex:0 0 auto}
  .dot.on{background:var(--ok);color:var(--ok)}
  h1{font-size:15px;letter-spacing:.18em;text-transform:uppercase;margin:0;font-weight:600}
  header .sub{font-family:var(--mono);font-size:11px;color:var(--dim);margin-left:auto}

  /* Tarja de status no topo. A borda da esquerda muda de cor conforme o estado. */
  .status{
    margin:18px 0;border:1px solid var(--line);border-left:3px solid var(--dim);
    background:var(--panel);border-radius:6px;padding:16px 18px;min-height:58px;
    display:flex;align-items:center;gap:14px;transition:border-color .2s;
  }
  .status.busy{border-left-color:var(--busy)}
  .status.ok{border-left-color:var(--ok)}
  .status.err{border-left-color:var(--err)}
  .status .tag{font-family:var(--mono);font-size:10px;letter-spacing:.15em;color:var(--dim);text-transform:uppercase}
  .status .msg{font-size:16px}
  /* Spinner que so aparece quando o sistema esta ocupado. */
  .spin{width:16px;height:16px;border:2px solid var(--line);border-top-color:var(--busy);border-radius:50%;animation:s .8s linear infinite;display:none}
  .status.busy .spin{display:block}
  @keyframes s{to{transform:rotate(360deg)}}

  /* Cartoes. No celular o grid de dois vira um so. */
  .grid{display:grid;grid-template-columns:1fr 1fr;gap:14px}
  @media(max-width:560px){.grid{grid-template-columns:1fr}}
  .card{background:var(--panel);border:1px solid var(--line);border-radius:6px;padding:16px}
  .card h2{font-size:11px;letter-spacing:.15em;text-transform:uppercase;color:var(--dim);margin:0 0 14px;font-weight:600}

  /* Mostrador grande de quantas digitais estao gravadas, com a barrinha embaixo. */
  .gauge{display:flex;align-items:baseline;gap:8px;font-family:var(--mono)}
  .gauge b{font-size:42px;color:var(--acc);line-height:1;font-weight:600}
  .gauge span{color:var(--dim);font-size:14px}
  .bar{height:6px;background:var(--panel2);border-radius:4px;margin-top:14px;overflow:hidden}
  .bar i{display:block;height:100%;background:var(--acc);width:0;transition:width .4s}

  /* Campos de formulario. */
  label{display:block;font-size:11px;letter-spacing:.08em;color:var(--dim);text-transform:uppercase;margin:0 0 5px}
  input{
    width:100%;background:var(--panel2);border:1px solid var(--line);color:var(--txt);
    font-family:var(--mono);font-size:15px;padding:10px 12px;border-radius:5px;margin-bottom:12px;
  }
  input:focus{outline:none;border-color:var(--acc)}
  .row{display:flex;gap:10px;flex-wrap:wrap}
  .row .id{flex:0 0 80px}
  .row .pill{flex:0 0 110px}

  /* Botoes. O .primary e o destacado (ambar cheio). */
  button{
    font-family:var(--sans);font-size:13px;font-weight:600;letter-spacing:.03em;cursor:pointer;
    border:1px solid var(--line);background:var(--panel2);color:var(--txt);
    padding:11px 14px;border-radius:5px;width:100%;transition:.15s;
  }
  button:hover:not(:disabled){border-color:var(--acc);color:var(--acc)}
  button:disabled{opacity:.4;cursor:not-allowed}
  button.primary{background:var(--acc);color:#1a1300;border-color:var(--acc)}
  button.primary:hover:not(:disabled){filter:brightness(1.1);color:#1a1300}
  .btnrow{display:flex;gap:10px;flex-wrap:wrap}
  .btnrow button{width:auto;flex:1;min-width:120px}

  /* Tabela de pacientes cadastrados. */
  table{width:100%;border-collapse:collapse;font-size:14px}
  th{font-size:10px;letter-spacing:.12em;text-transform:uppercase;color:var(--dim);text-align:left;padding:0 0 8px;font-weight:600}
  td{padding:9px 0;border-top:1px solid var(--line);font-family:var(--mono)}
  td.nm{font-family:var(--sans)}
  .idtag{display:inline-block;background:var(--panel2);border:1px solid var(--line);border-radius:4px;padding:1px 8px;color:var(--acc)}
  .ctag{display:inline-block;min-width:26px;text-align:center;background:var(--panel2);border:1px solid var(--line);border-radius:4px;padding:1px 6px}
  .del{width:auto;padding:5px 10px;font-size:11px}
  .del:hover:not(:disabled){border-color:var(--err);color:var(--err)}
  .empty{color:var(--dim);font-size:13px;padding:16px 0;text-align:center}
  /* O botao de apagar tudo fica vermelho no hover, para chamar atencao. */
  .danger{margin-top:14px}
  .danger button:hover:not(:disabled){border-color:var(--err);color:var(--err)}

  /* Registro de dispensacao (vai descendo conforme os eventos chegam). */
  .log{font-family:var(--mono);font-size:12px;max-height:180px;overflow:auto;background:var(--panel2);border:1px solid var(--line);border-radius:5px;padding:10px}
  .log div{padding:2px 0;border-bottom:1px solid #1f262a}
  .log .ok{color:var(--ok)} .log .jam{color:var(--err)} .log .info{color:var(--dim)} .log .hi{color:var(--acc)}
</style>
</head>
<body>
<div class="wrap">

  <!-- Cabecalho: bolinha de conexao, titulo e o resuminho do hardware. -->
  <header>
    <span class="dot" id="conn"></span>
    <h1>Farmacia Biometrica</h1>
    <span class="sub" id="host">AS608 &middot; ESP32 &middot; 2x 28BYJ-48</span>
  </header>

  <!-- Tarja de status. O texto e a cor sao atualizados pelo ESP32. -->
  <div class="status" id="status">
    <div class="spin"></div>
    <div>
      <div class="tag" id="stag">Sistema</div>
      <div class="msg" id="smsg">Conectando...</div>
    </div>
  </div>

  <div class="grid">
    <!-- Mostrador de quantas digitais estao gravadas no sensor. -->
    <div class="card">
      <h2>Banco do Sensor</h2>
      <div class="gauge"><b id="count">--</b><span>/ <span id="cap">--</span> digitais</span></div>
      <div class="bar"><i id="barfill"></i></div>
    </div>
    <!-- Botao para ler a digital e dispensar. A leitura so acontece ao clicar. -->
    <div class="card">
      <h2>Dispensar</h2>
      <button id="btnId" onclick="identify()">Ler digital e dispensar agora</button>
    </div>
  </div>

  <!-- Cadastro: liga uma digital nova a um nome e a quantidade de pilulas. -->
  <div class="card" style="margin-top:14px">
    <h2>Cadastrar prescricao</h2>
    <div class="row">
      <div class="id">
        <label>ID</label>
        <input id="inId" type="number" min="1" placeholder="1">
      </div>
      <div style="flex:1;min-width:150px">
        <label>Paciente</label>
        <input id="inName" type="text" maxlength="32" placeholder="Ex: Joao Silva">
      </div>
      <div class="pill">
        <label>Pilulas Comp.1</label>
        <input id="inC1" type="number" min="0" max="50" value="1">
      </div>
      <div class="pill">
        <label>Pilulas Comp.2</label>
        <input id="inC2" type="number" min="0" max="50" value="0">
      </div>
    </div>
    <button class="primary" id="btnEnroll" onclick="enroll()">Iniciar cadastro biometrico</button>
  </div>

  <!-- Controles de teste: gira cada disco uma volta para calibrar. -->
  <div class="card" style="margin-top:14px">
    <div class="btnrow">
      <button id="btnJog1" onclick="jog(1)">Girar disco 1 (1 pilula)</button>
      <button id="btnJog2" onclick="jog(2)">Girar disco 2 (1 pilula)</button>
    </div>
  </div>

  <!-- Lista de pacientes cadastrados, com botoes de dispensar e apagar. -->
  <div class="card" style="margin-top:14px">
    <h2>Prescricoes cadastradas</h2>
    <table>
      <thead><tr><th style="width:54px">ID</th><th>Paciente</th><th style="width:60px">C1</th><th style="width:60px">C2</th><th style="width:160px"></th></tr></thead>
      <tbody id="rows"></tbody>
    </table>
    <div class="empty" id="emptyMsg" style="display:none">Nenhuma prescricao cadastrada ainda.</div>
    <div class="danger"><button onclick="clearAll()" id="btnClear">Apagar TODAS as prescricoes</button></div>
  </div>

  <!-- Log do que vai acontecendo durante a dispensacao. -->
  <div class="card" style="margin-top:14px">
    <h2>Registro de dispensacao</h2>
    <!-- Botao de confirmacao manual: o operador clica depois de ver as pilulas caindo. -->
    <div class="btnrow" style="margin-bottom:10px">
      <button id="btnConfirm" onclick="confirmQueda()">Confirmar queda</button>
    </div>
    <div class="log" id="log"><div class="info">Aguardando eventos...</div></div>
  </div>
</div>

<script>
// Estado global: a conexao WebSocket e um flag de "travado" (enquanto o ESP32
// esta ocupado, os botoes ficam desabilitados).
let ws, locked=false;
// Atalho para document.getElementById.
const $=id=>document.getElementById(id);

// Abre a conexao com o ESP32 e religa sozinho se cair.
function connect(){
  ws=new WebSocket(`ws://${location.host}/ws`);
  ws.onopen =()=>{ $('conn').classList.add('on'); setStatus('sistema','Sistema online.'); };
  ws.onclose=()=>{ $('conn').classList.remove('on'); setStatus('err','Conexao perdida. Reconectando...'); setLock(false); setTimeout(connect,1500); };
  ws.onmessage=e=>handle(JSON.parse(e.data));
}
// Envia um objeto como JSON, se a conexao estiver de pe.
function send(o){ if(ws&&ws.readyState===1) ws.send(JSON.stringify(o)); }

// Roteador das mensagens que chegam do ESP32, separadas pelo campo "type".
function handle(m){
  if(m.type==='status')   setStatus(m.state,m.msg);
  if(m.type==='busy')     setLock(m.busy);
  if(m.type==='list')     renderList(m);
  if(m.type==='result'){
    if(m.ok){
      setStatus('ok',`Identificado: ID ${m.id} (${m.name||'sem nome'}) - confianca ${m.confidence}`);
      log(`Paciente ID ${m.id} (${m.name||'sem nome'}) reconhecido. Receita: C1=${m.c1} C2=${m.c2}`,'hi');
    } else {
      setStatus('err','Digital nao reconhecida.');
      log('Tentativa nao reconhecida.','jam');
    }
  }
  if(m.type==='dispense'){
    if(m.state==='start') log(`Comp.${m.comp}: dispensando pilula ${m.pill}/${m.total}...`,'info');
    if(m.state==='ok')    log(`Comp.${m.comp}: pilula ${m.pill}/${m.total} dispensada.`,'ok');
    if(m.state==='done')  log(`Dispensacao concluida. ${m.total} pilula(s) entregue(s).`,'ok');
    if(m.state==='empty') log('Paciente sem prescricao (0 pilulas).','info');
  }
}

// Atualiza a tarja de status (cor + rotulo + texto).
function setStatus(state,msg){
  const s=$('status'); s.className='status'+(state==='ok'?' ok':state==='err'?' err':state==='busy'?' busy':'');
  $('stag').textContent={ok:'Sucesso',err:'Atencao',busy:'Aguardando',sistema:'Sistema'}[state]||'Sistema';
  $('smsg').textContent=msg;
}
// Liga/desliga o estado travado, desabilitando os botoes que mexem em hardware.
function setLock(b){
  locked=b;
  ['btnId','btnEnroll','btnClear','btnJog1','btnJog2'].forEach(id=>$(id).disabled=b);
  document.querySelectorAll('.del').forEach(x=>x.disabled=b);
}
// Redesenha o mostrador e a tabela de pacientes com a lista que veio do ESP32.
function renderList(m){
  $('count').textContent=m.count; $('cap').textContent=m.capacity;
  $('barfill').style.width=m.capacity?Math.min(100,m.count/m.capacity*100)+'%':'0';
  const tb=$('rows'); tb.innerHTML='';
  const items=(m.items||[]).sort((a,b)=>a.id-b.id);
  $('emptyMsg').style.display=items.length?'none':'block';
  for(const it of items){
    const tr=document.createElement('tr');
    tr.innerHTML=`<td><span class="idtag">${it.id}</span></td>`+
      `<td class="nm">${esc(it.name)}</td>`+
      `<td><span class="ctag">${it.c1}</span></td>`+
      `<td><span class="ctag">${it.c2}</span></td>`+
      `<td class="btnrow"><button class="del" onclick="dispenseId(${it.id})">Dispensar</button>`+
      `<button class="del" onclick="del(${it.id})">Apagar</button></td>`;
    tb.appendChild(tr);
  }
}
// Escapa texto para nao quebrar o HTML (nome do paciente vem do usuario).
function esc(s){const d=document.createElement('div');d.textContent=s||'';return d.innerHTML;}
// Adiciona uma linha no log com horario, limitando o historico a 60 linhas.
function log(text,cls){
  const l=$('log');
  if(l.children.length===1 && l.firstChild.textContent.startsWith('Aguardando')) l.innerHTML='';
  const d=document.createElement('div'); d.className=cls||'info';
  const t=new Date().toLocaleTimeString();
  d.textContent=`[${t}] ${text}`;
  l.appendChild(d); l.scrollTop=l.scrollHeight;
  while(l.children.length>60) l.removeChild(l.firstChild);
}

// Daqui para baixo: cada funcao corresponde a um botao da pagina.

// Valida os campos e manda cadastrar a digital nova.
function enroll(){
  if(locked)return;
  const id=parseInt($('inId').value,10), name=$('inName').value.trim();
  const c1=parseInt($('inC1').value,10)||0, c2=parseInt($('inC2').value,10)||0;
  if(!id||id<1){ setStatus('err','Informe um ID valido (>= 1).'); return; }
  if(!name){ setStatus('err','Informe o nome do paciente.'); return; }
  if(c1<0||c2<0){ setStatus('err','Quantidade de pilulas invalida.'); return; }
  send({cmd:'enroll',id,name,c1,c2});
  $('inName').value=''; $('inId').value=''; $('inC1').value='1'; $('inC2').value='0';
}
// Le a digital encostada e dispensa para o paciente reconhecido.
function identify(){ if(!locked) send({cmd:'identify'}); }
// Dispensa direto por id, sem precisar do dedo (botao da tabela).
function dispenseId(id){ if(!locked) send({cmd:'dispenseId',id}); }
// Apaga uma prescricao, pedindo confirmacao antes.
function del(id){ if(!locked && confirm('Apagar prescricao ID '+id+'?')) send({cmd:'delete',id}); }
// Apaga tudo, com confirmacao.
function clearAll(){ if(!locked && confirm('Apagar TODAS as prescricoes? Esta acao nao pode ser desfeita.')) send({cmd:'clear'}); }
// Gira um disco uma volta (teste de bancada).
function jog(motor){ if(!locked) send({cmd:'jog',motor}); }
// Confirmacao manual de queda: so registra no log, sem comunicar com o ESP32.
function confirmQueda(){ log('Queda confirmada manualmente.','ok'); }

// Conecta assim que a pagina carrega.
connect();
</script>
</body>
</html>
)rawliteral";
