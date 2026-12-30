function openSolsticeGuide(){ // The embedded guide is independent of the current controller connection.
  const g=document.getElementById('solsticeGuide'); // Keep each window's reading position private.
  if(!g)return; // A guide can only open after the local document has loaded.
  if(!g.ready){ // Attach handlers once per window.
    const find=g.querySelector('#guideFind'),list=g.querySelector('#guideTopics'),reader=g.querySelector('.guideReader'); // Only search within this dialog.
    const previous=g.querySelector('#guidePrevious'),back=g.querySelector('#guideBack'),empty=g.querySelector('#guideEmpty'); // Separate chapter history from the narrow window's contents button.
    const pages=Array.from(reader.children),entries=[],groups=[],trail=[]; // Build navigation in the same order as the manual.
    const titles=pages.map(p=>p.querySelector('h2').textContent); // Share chapter names between buttons and screen readers.
    const contents=pages.map(p=>p.textContent.toLowerCase()); // Search local text once per keystroke without parsing HTML.
    let current=-1; // No chapter has yet been selected.
    function show(index,focus,position){ // Use one path for links, search and the contents list.
      current=index; // The selected chapter can be empty after a search.
      pages.forEach((page,i)=>{page.hidden=i!==index;entries[i].setAttribute('aria-current',i===index?'page':'false')}); // A single article is visible at a time.
      empty.hidden=index>=0;previous.hidden=!trail.length; // Hide unavailable actions.
      if(index<0)return; // No old chapter should be visible for an empty result.
      reader.setAttribute('aria-label',titles[index]); // Announce the current topic to a screen reader.
      if(focus){g.classList.add('reading');reader.focus({preventScroll:true})} // Narrow windows show either the contents or the reader.
      reader.scrollTop=position||0; // A previous link restores its original scroll position.
      const query=find.value.trim().toLowerCase(); // Look for a matching passage before moving the reader.
      if(query&&position===undefined){ // Leave an explicitly restored position alone.
        const hit=Array.from(pages[index].querySelectorAll('h3,p,li,tr')).find(el=>el.textContent.toLowerCase().includes(query)); // Match words and punctuation literally.
        if(hit)hit.scrollIntoView({block:'center'}); // Skip directly to the first matching paragraph or table row.
      } // End passage positioning.
      if(focus)entries[index].scrollIntoView({block:'nearest'}); // Follow the selection when navigating between distant chapters.
    } // End chapter navigation.
    function visit(index,linked){ // Remember the calling chapter for the Back button.
      if(current>=0&&current!==index)trail.push({index:current,position:reader.scrollTop,query:find.value}); // Preserve a search when following a link.
      if(trail.length>40)trail.shift(); // Bound the history of this window.
      if(linked){find.value='';filter()} // Reveal linked chapters outside the current results.
      show(index,true); // Use the full width in a narrow window.
    } // End explicit chapter visit.
    pages.forEach((page,i)=>{ // Create a grouped table of contents directly from the installed book.
      if(page.dataset.group){ // Each labelled section starts a new group.
        const title=document.createElement('h3');title.textContent=page.dataset.group;list.appendChild(title); // Give each heading its own accessible label.
        groups.push({title,items:[]}); // Only show a group if it contains a match.
      } // End group setup.
      const button=document.createElement('button');button.type='button';button.textContent=titles[i]; // Keep the full chapter name available even in a narrow window.
      button.onclick=()=>visit(i);entries.push(button);list.appendChild(button);groups[groups.length-1].items.push(button); // Never navigate away from the app.
    }); // End table of contents.
    function filter(){ // Multiple words may appear in any order in the same chapter.
      const terms=find.value.trim().toLowerCase().split(/\s+/); // Whitespace alone restores every chapter.
      entries.forEach((button,i)=>button.hidden=!terms.every(t=>contents[i].includes(t))); // Keep only matching chapters.
      groups.forEach(group=>group.title.hidden=group.items.every(item=>item.hidden)); // Remove headings for empty groups.
      list.scrollTop=0;return entries.findIndex(button=>!button.hidden); // Start the search at the top of the list.
    } // End chapter filtering.
    find.oninput=()=>{trail.length=0;show(filter(),false)}; // A new search starts a fresh reading path.
    find.onkeydown=e=>{if(e.key==='Enter'){e.preventDefault();const b=entries.find(b=>!b.hidden);if(b)b.click()}}; // Open the first result with the keyboard.
    reader.onclick=e=>{ // Links jump inside the installed guide and never change the controller page.
      const link=e.target.closest('a[href^="#"]');if(!link)return; // Leave text selection alone.
      e.preventDefault();const index=pages.findIndex(p=>p.dataset.chapter===link.hash.slice(1));if(index<0)return; // Only navigate to a known chapter.
      visit(index,true); // Follow the link and keep the previous reading position.
    }; // End internal links.
    previous.onclick=()=>{const last=trail.pop();if(last){find.value=last.query;filter();show(last.index,true,last.position)}}; // Restore the previous search and reading position.
    back.onclick=()=>{g.classList.remove('reading');find.focus()}; // Let narrow windows return to their contents.
    g.querySelector('#guideClose').onclick=()=>g.close(); // Escape also closes the native dialog.
    g.onclose=()=>{if(current<0){find.value='';show(filter(),false)}}; // Never reopen with an empty search result.
    g.ready=true;show(0,false); // Start with the installation procedure.
  } // End first open.
  if(!g.open)g.showModal(); // Leave the current screen and its unsaved changes in place.
  g.classList.remove('reading');g.querySelector('#guideFind').focus(); // Keyboard users can search as soon as the guide opens.
} // End local reader.
document.addEventListener('keydown',e=>{if(e.key==='F1'){e.preventDefault();openSolsticeGuide()}}); // Keep F1 available inside the Windows reading pane.
