#pragma once
// Página do controle pelo celular (servida pelo RemoteServer). HTML, CSS e JS num arquivo só,
// sem nada da internet: funciona numa rede Wi-Fi sem internet. As cores vêm do tema do Palco
// (campo "tema" do estado). Partes separadas porque o MSVC limita cada literal a ~16 KB.
#include <string>

inline const std::string& remotePageHtml() {
    static const std::string page = std::string(R"PALCOHTML(<!DOCTYPE html>
<html lang="pt-BR">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, maximum-scale=1, user-scalable=no, viewport-fit=cover">
<meta name="apple-mobile-web-app-capable" content="yes">
<meta name="mobile-web-app-capable" content="yes">
<meta name="apple-mobile-web-app-status-bar-style" content="black-translucent">
<meta name="apple-mobile-web-app-title" content="Palco">
<meta name="theme-color" content="#111214">
<title>Palco · Controle</title>
<style>
:root{--bg:#111214;--surf:#1c1d21;--surf2:#26282d;--text:#f2f2f5;--muted:#8e8e96;--accent:#0a84ff;--red:#ff6961;--amber:#ff9f0a;--green:#30d158}
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}
html,body{margin:0;background:var(--bg);color:var(--text);font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,Inter,sans-serif;
  -webkit-user-select:none;user-select:none;touch-action:manipulation;overscroll-behavior:none}
body{padding:calc(env(safe-area-inset-top) + 10px) 14px calc(env(safe-area-inset-bottom) + 20px)}
button{font:inherit;color:inherit;border:0;background:none;padding:0;cursor:pointer;touch-action:manipulation}
.hidden{display:none!important}
#bar{display:flex;align-items:center;gap:8px;font-size:13px;color:var(--muted);min-height:20px}
#dot{width:9px;height:9px;border-radius:50%;background:var(--red);flex:none}
#dot.on{background:var(--green)}
#bar .sp{flex:1}
#title{font-size:24px;font-weight:700;margin:10px 0 2px;line-height:1.15;overflow:hidden;text-overflow:ellipsis;display:-webkit-box;-webkit-line-clamp:2;-webkit-box-orient:vertical}
#meta{font-size:15px;color:var(--muted);display:flex;gap:10px;flex-wrap:wrap}
#meta b{color:var(--text);font-weight:600}
#prog{height:6px;border-radius:3px;background:var(--surf2);margin:12px 0 4px;overflow:hidden}
#prog i{display:block;height:100%;width:0;background:var(--accent);border-radius:3px}
#times{display:flex;justify-content:space-between;font-size:13px;color:var(--muted);font-variant-numeric:tabular-nums}
#transport{display:grid;grid-template-columns:1fr 1.5fr 1fr;gap:12px;align-items:center;margin:16px 0 8px}
.side{height:72px;border-radius:18px;background:var(--surf);display:flex;flex-direction:column;align-items:center;justify-content:center;gap:2px;font-size:12px;color:var(--muted)}
.side svg{width:28px;height:28px;fill:var(--text)}
.side:active{background:var(--surf2)}
#play{position:relative;height:108px;border-radius:26px;background:var(--accent);display:flex;flex-direction:column;align-items:center;justify-content:center;gap:4px;
  font-size:13px;font-weight:600;color:#fff;overflow:hidden;box-shadow:0 0 0 0 transparent;transition:box-shadow .2s}
#play svg{width:44px;height:44px;fill:#fff;position:relative}
#play span{position:relative}
#play.playing{background:var(--surf);color:var(--text);box-shadow:0 0 0 3px var(--green);animation:blink 1.1s ease-in-out infinite}
#play.playing svg{fill:var(--red)}
#play.cue{background:var(--green);color:#fff;box-shadow:none;animation:none}
#play.cue svg{fill:#fff}
#play .fill{position:absolute;left:0;top:0;bottom:0;width:0;background:var(--red);opacity:.35}
@keyframes blink{50%{box-shadow:0 0 0 3px transparent}}
#hint{text-align:center;font-size:12px;color:var(--muted);min-height:16px;margin-bottom:6px}
h2{font-size:13px;font-weight:600;color:var(--muted);text-transform:uppercase;letter-spacing:.06em;margin:20px 2px 10px;display:flex;justify-content:space-between}
h2 small{text-transform:none;letter-spacing:0;font-weight:500}
#secs{display:grid;grid-template-columns:repeat(auto-fill,minmax(98px,1fr));gap:8px}
.sec{position:relative;min-height:62px;border-radius:14px;padding:8px 10px;text-align:left;display:flex;flex-direction:column;justify-content:space-between;
  background:var(--surf);border:2px solid transparent;overflow:hidden}
.sec .sw{position:absolute;left:0;top:0;bottom:0;width:6px}
.sec .nm{font-size:15px;font-weight:650;line-height:1.15;padding-left:4px;word-break:break-word}
.sec .bars{font-size:11px;color:var(--muted);padding-left:4px}
.sec.cur{color:#fff}
.sec.cur .bars{color:rgba(255,255,255,.8)}
.sec.cur.dark{color:#15161a}
.sec.cur.dark .bars{color:rgba(0,0,0,.6)}
.sec.pend{border-color:var(--text);animation:pulse .8s ease-in-out infinite}
.sec .tag{position:absolute;right:6px;bottom:7px;font-size:10px;font-weight:700;background:var(--text);color:var(--bg);border-radius:6px;padding:1px 5px}
@keyframes pulse{50%{border-color:transparent}}
#toggles{display:grid;grid-template-columns:repeat(4,1fr);gap:8px}
.tg{height:70px;border-radius:16px;background:var(--surf);display:flex;flex-direction:column;align-items:center;justify-content:center;gap:4px;font-size:12px;color:var(--muted)}
.tg svg{width:26px;height:26px;fill:var(--muted)}
.tg.on{background:var(--accent);color:#fff}
.tg.on svg{fill:#fff}
.tg.warn{background:var(--amber);color:#111}
.tg.warn svg{fill:#111}
#list{display:flex;flex-direction:column;gap:6px}
.song{display:flex;align-items:center;gap:12px;padding:12px;border-radius:14px;background:var(--surf);text-align:left;width:100%}
.song .n{width:24px;text-align:center;color:var(--muted);font-variant-numeric:tabular-nums;font-size:14px;flex:none}
.song .t{flex:1;font-size:16px;font-weight:550;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.song .k{font-size:13px;color:var(--muted);flex:none}
.song.cur{box-shadow:inset 0 0 0 2px var(--accent)}
.song.cur .n{color:var(--accent)}
.song.cue{box-shadow:inset 0 0 0 2px var(--green)}
.badge{font-size:11px;font-weight:700;border-radius:6px;padding:2px 6px;flex:none}
.badge.g{background:var(--green);color:#fff}
.badge.a{background:var(--accent);color:#fff}
#empty{color:var(--muted);font-size:14px;padding:8px 2px}
#login{position:fixed;inset:0;background:var(--bg);display:flex;flex-direction:column;align-items:center;justify-content:center;padding:24px;gap:14px;z-index:5}
#login h1{font-size:22px;margin:0}
#login p{color:var(--muted);text-align:center;margin:0;font-size:15px;max-width:320px}
#code{font-size:34px;letter-spacing:.4em;text-align:center;width:220px;padding:12px 0 12px .4em;border-radius:16px;border:2px solid var(--surf2);background:var(--surf);color:var(--text);outline:none}
#code:focus{border-color:var(--accent)}
#go{background:var(--accent);color:#fff;font-weight:600;padding:14px 40px;border-radius:14px;font-size:17px}
#err{color:var(--red);font-size:14px;min-height:18px}
.mx{display:flex;align-items:center;gap:10px;margin-bottom:6px;background:var(--surf);border-radius:14px;padding:6px 12px}
.mx label{width:54px;font-size:14px;font-weight:600}
.mx input[type=range]{flex:1;height:34px;accent-color:var(--accent)}
.mx output{width:48px;text-align:right;font-size:13px;color:var(--muted);font-variant-numeric:tabular-nums}
.stp{display:flex;align-items:center;gap:8px;background:var(--surf);border-radius:14px;padding:8px 10px;margin-bottom:6px}
.stp .lb{flex:1;font-size:14px}.stp .lb b{display:block;font-size:17px}
.stp button{width:52px;height:46px;border-radius:12px;background:var(--surf2);font-size:24px;font-weight:600}
.stp button:active{background:var(--accent);color:#fff}
.stp button.rs{font-size:13px;width:auto;padding:0 12px}
.stp.off{opacity:.45;pointer-events:none}
#arrs{display:flex;flex-wrap:wrap;gap:8px}
.arr{padding:12px 16px;border-radius:14px;background:var(--surf);font-size:15px;font-weight:550;border:2px solid transparent}
.arr.on{border-color:var(--accent);background:var(--surf2)}
#toast{position:fixed;left:50%;bottom:calc(env(safe-area-inset-bottom) + 18px);transform:translateX(-50%);background:var(--surf2);color:var(--text);padding:10px 16px;border-radius:12px;font-size:14px;opacity:0;transition:opacity .2s;pointer-events:none;z-index:6;max-width:90vw;text-align:center}
#toast.show{opacity:1}
</style>
</head>
)PALCOHTML") + std::string(R"PALCOHTML(<body>
<div id="login" class="hidden">
  <h1>Palco</h1>
  <p>Digite o código que aparece no Palco, em MIDI › Controle pelo celular.</p>
  <input id="code" inputmode="numeric" pattern="[0-9]*" maxlength="4" autocomplete="off">
  <div id="err"></div>
  <button id="go">Entrar</button>
</div>

<div id="bar"><span id="dot"></span><span id="conn">Conectando…</span><span class="sp"></span><span id="pos"></span></div>
<div id="title">—</div>
<div id="meta"></div>
<div id="prog"><i></i></div>
<div id="times"><span id="t0"></span><span id="t1"></span></div>

<div id="transport">
  <button class="side" id="prev" aria-label="Música anterior"><svg viewBox="0 0 24 24"><path d="M6 6h2v12H6zm3.5 6 8.5 6V6z"/></svg>Anterior</button>
  <button id="play" aria-label="Tocar"><div class="fill"></div><svg viewBox="0 0 24 24"><path id="playIcon" d="M8 5v14l11-7z"/></svg><span id="playLbl">Tocar</span></button>
  <button class="side" id="next" aria-label="Próxima música"><svg viewBox="0 0 24 24"><path d="M6 18l8.5-6L6 6v12zM16 6v12h2V6h-2z"/></svg>Próxima</button>
</div>
<div id="hint"></div>

<h2><span>Seções</span><small id="quant"></small></h2>
<div id="secs"></div>

<h2><span>Controles</span></h2>
<div id="toggles">
  <button class="tg" id="tgLoop"><svg viewBox="0 0 24 24"><path d="M7 7h10v3l4-4-4-4v3H5v6h2V7zm10 10H7v-3l-4 4 4 4v-3h12v-6h-2v4z"/></svg>Repetir</button>
  <button class="tg" id="tgFade"><svg viewBox="0 0 24 24"><path d="M3 20h18v-2C14 18 9 12 3 4v16z"/></svg><span id="fadeLbl">Fade</span></button>
  <button class="tg" id="tgPad"><svg viewBox="0 0 24 24"><path d="M2 13h2c1.5-6 3.5-6 5 0s3.5 6 5 0 3.5-6 5 0h3v-2h-1.6c-2-6.8-6.8-6.8-8.4 0-1.2 5-2.2 5-3.4 0C6.6 4.2 2.6 5.2 2 11z"/></svg><span id="padLbl">Pad</span></button>
  <button class="tg" id="tgClick"><svg viewBox="0 0 24 24"><path d="M12 2 6 22h12L12 2zm1 4.6 1.3 4.4H12.6l-1.8 2.6 1.6 1.2 2.3-3.3 2.4 8.5H7.9z"/></svg><span id="clickLbl">Click</span></button>
</div>

<h2><span>Tom e andamento</span></h2>
<div class="stp" id="stTom"><button id="tomM">−</button><div class="lb">Tom<b id="tomV"></b></div><button class="rs" id="tomZ">Original</button><button id="tomP">+</button></div>
<div class="stp" id="stAnd"><button id="andM">−</button><div class="lb">Andamento<b id="andV"></b></div><button class="rs" id="andZ">Original</button><button id="andP">+</button></div>

<div id="arrBox" class="hidden"><h2><span>Arranjo</span><small>só parado</small></h2><div id="arrs"></div></div>

<h2><span>Mixer</span></h2>
<div id="mixer"></div>

<h2><span>Setlist</span><small id="count"></small></h2>
<div id="list"></div>
<div id="empty" class="hidden">A setlist está vazia no Palco.</div>
<div id="toast"></div>
)PALCOHTML") + std::string(R"PALCOHTML(<script>
(function(){
"use strict";
var $=function(id){return document.getElementById(id)};
var code=new URLSearchParams(location.search).get("c")||localStorage.getItem("palcoCodigo")||"";
if(new URLSearchParams(location.search).get("c")){localStorage.setItem("palcoCodigo",code);history.replaceState(null,"",location.pathname)}
var st=null,lastOk=0,busy=false,themeKey="";

function esc(s){return String(s).replace(/[&<>"']/g,function(c){return{"&":"&amp;","<":"&lt;",">":"&gt;","\"":"&quot;","'":"&#39;"}[c]})}
function mmss(s){if(s==null||s<0)return"";s=Math.floor(s);return Math.floor(s/60)+":"+("0"+(s%60)).slice(-2)}
function buzz(){if(navigator.vibrate)navigator.vibrate(12)}
var toastT=0;
function toast(t){var e=$("toast");e.textContent=t;e.classList.add("show");clearTimeout(toastT);toastT=setTimeout(function(){e.classList.remove("show")},1800)}

function showLogin(msg){$("login").classList.remove("hidden");$("err").textContent=msg||"";setTimeout(function(){$("code").focus()},50)}
$("go").onclick=function(){var v=$("code").value.replace(/\D/g,"");if(v.length<4){$("err").textContent="O código tem 4 números.";return}
  code=v;localStorage.setItem("palcoCodigo",code);$("login").classList.add("hidden");poll()};
$("code").addEventListener("keydown",function(e){if(e.key==="Enter")$("go").onclick()});

function req(path){
  var ctl=window.AbortController?new AbortController():null;
  var t=setTimeout(function(){if(ctl)ctl.abort()},2500);
  return fetch(path,{method:path.indexOf("/acao")===0?"POST":"GET",cache:"no-store",signal:ctl?ctl.signal:undefined})
    .then(function(r){clearTimeout(t);
      if(r.status===403){var had=!!code;code="";localStorage.removeItem("palcoCodigo");showLogin(had?"Código errado. Confira no Palco.":"");throw new Error("codigo")}
      if(r.status===429){showLogin("Muitas tentativas. Espere 1 minuto.");throw new Error("bloqueado")}
      return r.json()})
    .then(function(j){lastOk=Date.now();st=j;render();return j});
}
function poll(){if(busy||!code)return;busy=true;req("/estado?c="+encodeURIComponent(code)).catch(function(){}).then(function(){busy=false})}
function act(a,i){buzz();var p="/acao?c="+encodeURIComponent(code)+"&a="+a+(i!=null?"&i="+i:"");
  req(p).catch(function(e){if(e.message!=="codigo")toast("Não chegou ao Palco. Confira o Wi-Fi.")})}
)PALCOHTML") + std::string(R"PALCOHTML(
function applyTheme(t){if(!t)return;var k=JSON.stringify(t);if(k===themeKey)return;themeKey=k;var r=document.documentElement.style;
  ["bg","surf","surf2","text","muted","accent"].forEach(function(n){if(t[n])r.setProperty("--"+n,t[n])});
  var m=document.querySelector('meta[name="theme-color"]');if(m&&t.bg)m.setAttribute("content",t.bg)}

function render(){
  if(!st)return;applyTheme(st.tema);
  var playing=!!st.tocando,cue=st.pronta;
  $("title").textContent=st.titulo||"Nenhuma música";
  var meta=[];if(st.tom)meta.push("Tom <b>"+esc(st.tom)+"</b>"+(st.transpose?" ("+(st.transpose>0?"+":"")+st.transpose+")":""));
  if(st.bpm)meta.push("<b>"+Math.round(st.bpm)+"</b> BPM");if(st.compasso)meta.push(esc(st.compasso));
  $("meta").innerHTML=meta.join(" · ");
  $("pos").textContent=st.musica>=0&&st.setlist?("Música "+(st.musica+1)+" de "+st.setlist.length):"";
  var hasDur=st.dur>0;$("prog").style.visibility=hasDur?"visible":"hidden";
  $("prog").firstChild.style.width=hasDur?Math.min(100,Math.max(0,100*st.pos/st.dur))+"%":"0";
  $("t0").textContent=hasDur?mmss(st.pos):"";$("t1").textContent=hasDur?"-"+mmss(st.dur-st.pos):"";
  var pb=$("play");pb.classList.toggle("playing",playing&&!(cue>=0));pb.classList.toggle("cue",playing&&cue>=0);
  $("playIcon").setAttribute("d",playing&&!(cue>=0)?"M6 6h12v12H6z":"M8 5v14l11-7z");
  $("playLbl").textContent=playing?(cue>=0?"Tocar a pronta":"Segure p/ parar"):"Tocar";
  var hint="";if(playing&&cue>=0&&st.setlist[cue])hint="“"+st.setlist[cue].t+"” está pronta: toque em Tocar (a atual sai com fade).";
  else if(playing)hint="Toque numa seção para pular ("+(st.quantizacao||"fim da seção")+"). Toque de novo para cancelar.";
  else if(st.secoes&&st.secoes.length)hint="Parado: toque numa seção para começar dali.";
  $("hint").textContent=hint;$("quant").textContent=playing?("Pulo: "+(st.quantizacao||"")):"";
  var secs=$("secs"),h="";(st.secoes||[]).forEach(function(s,i){
    var cur=i===st.secao,pend=i===st.pendente;
    var bg=cur?s.cor:"",cls="sec"+(cur?" cur":"")+(pend?" pend":"")+(cur&&st.tema&&st.tema.secEscuro?" dark":"");
    h+='<button class="'+cls+'" data-i="'+i+'"'+(cur?' style="background:'+s.cor+'"':"")+'><span class="sw" style="background:'+s.cor+'"></span>'+
      '<span class="nm">'+esc(s.n)+'</span><span class="bars">'+(s.c?s.c+" comp.":"")+'</span>'+
      (pend?'<span class="tag">PRÓXIMA</span>':(cur&&st.repetir?'<span class="tag">REPETE</span>':""))+'</button>'});
  if(!st.secoes||!st.secoes.length)h='<div id="empty">'+(st.musica>=0?"Esta música não tem seções marcadas.":"")+'</div>';
  secs.innerHTML=h;
  $("tgLoop").classList.toggle("on",!!st.repetir);
  var f=$("tgFade");f.classList.toggle("on",st.fade===1);f.classList.toggle("warn",st.fade===-1||(st.fade===0&&st.fadeNivel<0.5));
  $("fadeLbl").textContent=st.fade===-1?"Saindo…":st.fade===1?"Entrando…":(st.fadeNivel<0.5?"Voltar":"Fade");
  $("tgPad").classList.toggle("on",!!st.pad);$("padLbl").textContent=st.pad&&st.padTom?"Pad "+st.padTom:"Pad";
  $("tgClick").classList.toggle("on",!!st.clickLivre);$("clickLbl").textContent=st.clickLivre?Math.round(st.clickBpm)+" BPM":"Click";
  var list=$("list"),lh="";(st.setlist||[]).forEach(function(s,i){var cur=i===st.musica,c=i===cue;
    lh+='<button class="song'+(cur?" cur":"")+(c?" cue":"")+'" data-i="'+i+'"><span class="n">'+(i+1)+'</span><span class="t">'+esc(s.t)+'</span>'+
      (c?'<span class="badge g">PRONTA</span>':cur&&playing?'<span class="badge a">TOCANDO</span>':'<span class="k">'+esc(s.tom||"")+'</span>')+'</button>'});
  list.innerHTML=lh;$("empty").classList.toggle("hidden",!!(st.setlist&&st.setlist.length));
  $("count").textContent=st.setlist&&st.setlist.length?st.setlist.length+" músicas":"";
  renderExtra();
}
)PALCOHTML") + std::string(R"PALCOHTML(

var MX=[["banda","Banda"],["click","Click"],["guia","Guia"],["pad","Pad"],["master","Master"]],mxDrag=0,mxLast=0;
(function(){var h="";MX.forEach(function(m,i){h+='<div class="mx"><label>'+m[1]+'</label><input type="range" min="0" max="66" step="1" data-k="'+m[0]+'" data-i="'+i+'"><output></output></div>'});
  $("mixer").innerHTML=h;
  $("mixer").addEventListener("input",function(e){var r=e.target;if(r.type!=="range")return;mxDrag=Date.now();dbTxt(r);
    if(Date.now()-mxLast>90){mxLast=Date.now();act("vol_"+r.dataset.k,+r.value)}});
  $("mixer").addEventListener("change",function(e){var r=e.target;if(r.type==="range"){act("vol_"+r.dataset.k,+r.value);mxDrag=Date.now()}});
})();
function dbTxt(r){var v=+r.value-60;r.nextSibling.textContent=v<=-59.5?"mudo":(v>0?"+":"")+v+" dB"}
function stp(id,a,b,z){$(id+"M").onclick=function(){act(a)};$(id+"P").onclick=function(){act(b)};$(id+"Z").onclick=function(){act(z)}}
stp("tom","tom_menos","tom_mais","tom_zero");stp("and","andam_menos","andam_mais","andam_zero");
function renderExtra(){
  if(st.vol&&Date.now()-mxDrag>1200){var rs=document.querySelectorAll("#mixer input");for(var i=0;i<rs.length&&i<st.vol.length;i++){rs[i].value=Math.round(st.vol[i]+60);dbTxt(rs[i])}}
  var t=st.tomVista||0;$("tomV").textContent=(st.tom?st.tom+" ":"")+(t?"("+(t>0?"+":"")+t+")":"original");
  var p=st.andamento||0;$("andV").textContent=(st.bpm?Math.round(st.bpm)+" BPM ":"")+(p?"("+(p>0?"+":"")+p+"%)":"original");
  $("stAnd").classList.toggle("off",st.andamOk===false);$("stTom").classList.toggle("off",st.musica<0);
  var ar=st.arranjos||[];$("arrBox").classList.toggle("hidden",!ar.length);
  var h='<button class="arr'+(st.arranjoAtivo?"":" on")+'" data-i="0">Original</button>';
  ar.forEach(function(n,i){h+='<button class="arr'+(st.arranjoAtivo===n?" on":"")+'" data-i="'+(i+1)+'">'+esc(n)+'</button>'});
  $("arrs").innerHTML=h;$("arrBox").style.opacity=st.tocando?".45":"1"}
$("arrs").addEventListener("click",function(e){var b=e.target.closest(".arr");if(!b)return;if(st&&st.tocando){toast("Troque o arranjo com a música parada.");return}act("arranjo",+b.dataset.i)});
$("secs").addEventListener("click",function(e){var b=e.target.closest(".sec");if(b)act("secao",+b.dataset.i)});
$("list").addEventListener("click",function(e){var b=e.target.closest(".song");if(!b)return;var i=+b.dataset.i;
  if(st&&st.tocando&&i!==st.musica&&i!==st.pronta)toast("Pronta. Toque em Tocar para trocar.");act("musica",i)});
$("prev").onclick=function(){act("anterior")};
$("next").onclick=function(){act("proxima")};
$("tgLoop").onclick=function(){act("repetir")};
$("tgFade").onclick=function(){act("fade")};
$("tgPad").onclick=function(){act("pad")};
$("tgClick").onclick=function(){if(st&&st.tocando){toast("O click livre só liga com a música parada.");return}act("clicklivre")};

// Play: tocar é um toque; parar pede segurar 0,6 s (um esbarrão no celular não para o show).
var hold=null,holdStart=0,fill=document.querySelector("#play .fill");
function stopsNow(){return st&&st.tocando&&!(st.pronta>=0)}
function holdFrame(){if(!hold)return;var k=Math.min(1,(Date.now()-holdStart)/600);fill.style.width=(k*100)+"%";
  if(k>=1){hold=null;fill.style.width="0";act("tocar");return}hold=requestAnimationFrame(holdFrame)}
function down(e){e.preventDefault();if(stopsNow()){holdStart=Date.now();hold=requestAnimationFrame(holdFrame)}else act("tocar")}
function up(){if(hold){cancelAnimationFrame(hold);hold=null;fill.style.width="0";if(Date.now()-holdStart<600)toast("Segure o botão para parar.")}}
var pb=$("play");
if(window.PointerEvent){pb.addEventListener("pointerdown",down);pb.addEventListener("pointerup",up);pb.addEventListener("pointercancel",up);pb.addEventListener("pointerleave",up)}
else{pb.addEventListener("touchstart",down,{passive:false});pb.addEventListener("touchend",up);pb.addEventListener("mousedown",down);pb.addEventListener("mouseup",up)}

setInterval(function(){var ok=Date.now()-lastOk<2500;$("dot").classList.toggle("on",ok);
  $("conn").textContent=ok?"Conectado ao Palco":"Sem conexão com o Palco"},500);
setInterval(poll,350);
document.addEventListener("visibilitychange",function(){if(!document.hidden)poll()});
if(code)poll();else showLogin("");
// Tela sempre acesa onde o navegador deixa (só em conexões seguras; no Wi-Fi local, ajuste o bloqueio de tela do celular).
try{if(navigator.wakeLock&&window.isSecureContext)navigator.wakeLock.request("screen").catch(function(){})}catch(e){}
})();
</script>
</body>
</html>
)PALCOHTML");
    return page;
}
