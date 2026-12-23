// wland client: the engine, view, input and window manager composed on one
// thread, for a page that just wants windows in a container.
//
//   import { createWland } from 'wland/client';
//   const wl = await createWland({ container: document.getElementById('desktop') });
//
// This entry also re-exports each part (engine, view, input, window manager)
// for embedders that compose differently: their own window frames (view
// `mount`, their own window manager). The engine alone, e.g. in a Worker, is
// also wland/engine. This file is the reference for how they fit together.
// The types below are the contract.

import { createEngine, createWsLink,                                                                       } from './engine.js';
import { createView, watchOutput,                                                                  } from './view.js';
import { createInput,            } from './input.js';
import { createWindowManager,                    } from './wm.js';
                                                              
import { createClipboardBridge,                      } from './clipboard.js';
import { createDndBridge,                                    } from './dnd.js';
import { reconnecting } from './link-ws.js';

export * from './engine.js';
export * from './view.js';
export * from './input.js';
export * from './wm.js';
export * from './clipboard.js';
export * from './dnd.js';

                               
                                                                            
                                                                        
                         
                                                                        
                                                                   
              
                                                                     
                                                                           
                                                                         
                                                                          
                                                   
                      
                                                                            
                                                                          
                                                                              
                                       
                         
                                                                            
                                                                            
                                                                          
                                                                        
                                                                           
                                                                          
                                                                             
                                                                      
                                                                            
                                                                         
                                                                             
                                     
                                                                     
                                                                          
                                                                            
                                                                        
                     
                                    
                                                                          
                                                                          
                                                                        
                                                               
                                                   
                  
                                                       
                                                          
                                                                    
                                                                         
                                                                 
                                                                             
                     
                 
                               
                                      
                                                                  
                                                                         
                                               
                              
                                                                          
                                                                          
                                                                       
                        
                                                           
                                                                     
                                                                         
                                                                           
                                                                       
                                          
                                                                   
                                                                        
                                                                        
                                                                        
                                                                          
                                                                     
                                                                          
                                                                  
                      
                                                                        
                                                                            
                                                                         
                                                                   
                                                                        
                                                                          
                                                                            
                                                                           
                                                    
                      
                                                                          
                                                                         
                                                                           
                                                                       
                                                                           
                                                                          
                                                                        
                                                                     
                                                                   
                                                                       
                                               
                                                                   
                                                                           
                                                                       
                                                                          
                                                                        
                                                                             
                                   
                               
                                                                         
                                                                      
                                                                          
                           
                                                                       
                                                  
                         
                                                         
                                                                           
                                                                          
                                                                        
                                                                            
                                                                          
                                                                      
                                                                           
                                                                           
                                                                            
                                                                       
                                
                                                                      
                                   
                                  
                                                                   
                                                                          
                                                                           
                                                                 
                                                    
                          
 

/** A row of a taskbar / window list. Minimized windows are listed too
 *  (hidden; restore() or raise() brings them back). */
                              
              
                
                                                             
                
                                                                       
                                         
                     
                   
                     
                      
                     
                                                                          
                                       
                
                   
                  
                                         
                                           
                                                                         
                                                                
                
                                                                         
                                                                      
                                                                      
                                                                   
                                     
 

                        
                 
             
               
                    
                                                                  
                                                                          
                                                                      
                                                                         
                                                                        
                        
                           
                                                                          
                                                                          
                                                                           
                                                                           
                                                  
                  
 

/** The display's frame interval (ms) from successive rAF timestamps: the
 *  median of the last 15 deltas, so dropped frames and a hidden tab's gap
 *  don't move it; 0 until 5 are known. rAF follows the display's refresh
 *  (timestamps are frame starts), which a page has no other way to learn.
 *  For an embedder composing the parts itself, as createWland's frame loop
 *  does: `const interval = frameInterval();` then, per rAF,
 *  `engine.tick(t, interval(t))`. Each call makes an independent estimator. */
export function frameInterval()                           {
  const deltas           = [];
  let last = -1, estimate = 0;
  return (time) => {
    if (last >= 0 && time > last) {
      deltas.push(time - last);
      if (deltas.length > 15) deltas.shift();
      if (deltas.length >= 5) {
        const sorted = [...deltas].sort((a, b) => a - b);
        estimate = sorted[sorted.length >> 1];
      }
    }
    last = time;
    return estimate;
  };
}

/** Resolves once the core is loaded and the link is starting; rejects if the
 *  wasm can't load or an option is invalid, having undone everything it set
 *  up (no listener, observer, element or link is left behind). */
export async function createWland(options              )                 {
  const { container, scale } = options;
  if (!container) throw new Error('createWland: options.container is required');
  // checked before anything exists (watchOutput would throw it too, later)
  if (scale != null && !(typeof scale === 'number' && Number.isFinite(scale) && scale > 0)) {
    throw new RangeError(`createWland: scale ${scale} is not a positive number`);
  }
  const onEvent = options.onEvent || (() => {});
  const onWindowsChange = options.onWindowsChange || (() => {});
  // a throwing consumer must not cost the others the event: report it
  // asynchronously (as the engine does for its own onEvent) and carry on
  const each = (handle                     , ev       ) => {
    try { handle(ev); } catch (e) { queueMicrotask(() => { throw e; }); }
  };
  const log = (line        ) => each(onEvent, { type: 'log', line });

  const view = createView({ container, webgl: options.webgl, log, onWindowsChange, mount: options.mount, unmount: options.unmount,
    focusOnMap: options.autoFocus !== false, manageDisplay: options.manageDisplay });
  // set before the link starts: events only flow after engine.start()
  let engine                    , input                   , wm                           ;
  let clip                         = null;
  let dnd                   = null;
  let output                         ;
  let raf = 0; // the frame loop's pending request; 0 = not running
  let disposed = false;
  // undo whatever exists, in dispose order; safe at any point of construction
  const teardown = () => {
    disposed = true;
    engine?.dispose(); // first: no event reaches the parts below any more
    cancelAnimationFrame(raf);
    output?.();
    wm?.dispose();
    dnd?.dispose();
    clip?.dispose();
    input?.dispose();
    view.dispose();
  };
  // the link is a session one (its scene synced since it opened): the
  // default link reconnects after a drop while this holds (a failed
  // attempt opens nothing and keeps it)
  let sessionLink = false;
  const defaultLink = () => {
    const ws = createWsLink(`${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}/ws`);
    return options.reconnect === false ? ws : reconnecting(ws, () => sessionLink && !disposed);
  };
  try {
    engine = await createEngine({
      wasm: options.wasm,
      link: options.link || defaultLink(),
      buffers: options.buffers,
      gpu: options.gpu,
      decorations: options.decorations,
      keymap: options.keymap,
      // a 2D-only view takes buffer-source commits swizzled by the core; a GL
      // view takes the rows as written (its shader swaps channels)
      rgba: !view.webgl,
      onEvent(ev) {
        if (ev.type === 'open') sessionLink = false;
        else if (ev.type === 'synced') sessionLink = true;
        // the view first: a commit's pixels are only valid during dispatch,
        // and may be invalid once anything has called back into the engine
        each(view.handle, ev);
        each(input .handle, ev);
        each(wm .handle, ev);
        if (clip) each(clip.handle, ev);
        if (dnd) each(dnd.handle, ev);
        each(onEvent, ev);
        // one frame loop for the engine's life (a stream link may open again)
        if (ev.type === 'open' && !raf && !disposed) raf = requestAnimationFrame(frame);
      },
    });
    if (options.clipboard !== false) clip = createClipboardBridge({ engine, container, log });
    input = createInput({ engine, view, container, onFocusChange: options.onFocusChange || onWindowsChange, clipboard: clip?.hooks,
      autoFocus: options.autoFocus });
    wm = createWindowManager({ engine, view, input, container, log,
      browserFullscreen: options.browserFullscreen, shortcuts: options.shortcuts, interactive: options.interactive,
      // window positions are the embedder's to tell when its frames place them
      positions: !options.mount });
    if (options.dnd !== false) {
      const o = typeof options.dnd === 'object' && options.dnd ? options.dnd : {};
      dnd = createDndBridge({ engine, view, input, container, log, files: o.files, filesTimeout: o.filesTimeout });
    }
    output = watchOutput(engine, container, scale);
  } catch (e) {
    teardown();
    throw e;
  }
  const eng = engine, inp = input, mgr = wm, out = output;

  // frame callbacks and presentation feedback follow the page's frame
  // clock; rAF's timestamps also measure the display's frame interval
  const interval = frameInterval();
  const frame = (t        ) => {
    eng.tick(t, interval(t));
    if (!disposed) raf = requestAnimationFrame(frame); // (an event may have disposed us)
  };

  eng.start();

  return {
    engine: eng, view, input: inp, wm: mgr,
    // inert after dispose (watchOutput's stop makes them no-ops)
    output: { setSize: out.setSize, setScale: out.setScale, state: out.state },
    dispose() {
      if (disposed) return;
      teardown();
    },
    windows: () => view.windows().map((w) => ({
      key: w.key,
      title: w.title,
      appId: w.appId,
      decorated: w.decorated,
      focused: inp.focused(w.conn, w.surface),
      maximized: w.maximized,
      fullscreen: w.fullscreen,
      minimized: w.minimized,
      raise() {
        if (view.window(w.conn, w.surface)?.minimized) return mgr.restore(w.conn, w.surface);
        view.raise(w.conn, w.surface);
        inp.focus(w.conn, w.surface);
      },
      minimize: () => mgr.minimize(w.conn, w.surface),
      restore: () => mgr.restore(w.conn, w.surface),
      setMaximized: (on         ) => mgr.setMaximized(w.conn, w.surface, on),
      setFullscreen: (on         ) => mgr.setFullscreen(w.conn, w.surface, on),
      close: () => eng.close(w.conn, w.surface),
      setVisible: (visible         ) => eng.setVisible(w.conn, w.surface, visible),
    })),
  };
}
