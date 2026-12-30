(function(){
  if(location.pathname!=="/" || !/^https?:$/.test(location.protocol) || typeof AbortController==="undefined")return;
  var controller=new AbortController(), timer=setTimeout(function(){controller.abort()},30000);
  var response=fetch("/?overview_state=1",{cache:"no-store",signal:controller.signal}).then(function(r){
    if(!r.ok)throw Error();return r.json();
  }).then(function(value){
    return value&&value.version&&value.battery?{value:value,at:performance.now()}:null;
  }).catch(function(){return null}).finally(function(){clearTimeout(timer)});
  window.solsticeFirstSnapshot={response:response,controller:controller};
})();
