import React, { useEffect, useLayoutEffect, useRef, useState } from 'react';
import { createRoot } from 'react-dom/client';
import '@fontsource-variable/jetbrains-mono';
import '../css/styles.css';
import editorSmall from '../media/editor-800.webp';
import editorLarge from '../media/editor-1919.webp';
import poster from '../media/demo.webp';
import demo from '../media/Example.mp4';
import { downloads, github, loadChannels, releases } from './releases.js';

function Header() {
  return (
    <header id="top">
      <a className="brand" href="#top" aria-label="Z home">Z</a>
      <nav aria-label="Main navigation">
        <a href="#editor">editor</a>
        <a href="#demo">demo</a>
        <a href="#download">downloads</a>
        <a href={github}>source ↗</a>
      </nav>
    </header>
  );
}

function Hero() {
  return (
    <section className="hero" aria-labelledby="title">
      <h1 id="title">Z <span>VIDEO EDITOR</span></h1>
      <nav className="actions" aria-label="Get started">
        <a href="#download">download Z</a>
        <a href="#beta">beta builds</a>
        <a href="#demo">watch demo</a>
      </nav>
      <figure id="editor" className="frame">
        <a href={editorLarge} aria-label="View full-size editor screenshot">
          <picture>
            <source media="(max-width: 540px)" srcSet={editorSmall} />
            <img width="1919" height="1032" fetchPriority="high" decoding="async"
              src={editorLarge} srcSet={`${editorSmall} 800w, ${editorLarge} 1919w`}
              sizes="(max-width: 1048px) 95vw, 1000px"
              alt="Z editing a datamosh effect with the effects library, inspector and multi-track timeline open" />
          </picture>
        </a>
        <figcaption><span>z / video editor</span> open source</figcaption>
      </figure>
      <p className="features">datamosh <b>·</b> shader effects <b>·</b> multi-track timeline</p>
    </section>
  );
}

function Demo() {
  const [playing, setPlaying] = useState(false);
  return (
    <section id="demo" aria-labelledby="demo-title">
      <h2 id="demo-title">See what Z can do.</h2>
      <p id="warning">This demo contains flashing effects.</p>
      <div className="frame">
        {playing ? (
          <video controls autoPlay playsInline src={demo} poster={poster} aria-label="Z Video Editor demo" />
        ) : (
          <button onClick={() => setPlaying(true)} aria-describedby="warning">
            <img loading="lazy" width="960" height="540" src={poster} alt="" />
            <span><b aria-hidden="true">▶</b> play demo · 0:21</span>
          </button>
        )}
      </div>
    </section>
  );
}

function formatSize(bytes) {
  if (bytes < 1e6) return `${Math.round(bytes / 1000)} KB`;
  return `${(bytes / 1e6).toFixed(bytes < 1e7 ? 1 : 0)} MB`;
}

function Channel({ id, title, channel, children }) {
  const release = channel?.release;
  const files = release ? downloads(release) : [];
  const fallback = id === 'beta' ? `${releases}?q=dev` : `${releases}/latest`;
  let status = 'Checking GitHub…';
  if (channel?.unavailable) status = 'Couldn’t check GitHub. Use the link above.';
  else if (channel && !release) status = `No recent ${title.toLowerCase()} build found.`;
  else if (release && !files.length) status = 'No packages available yet. Check the release notes.';

  return (
    <article id={id} aria-labelledby={`${id}-title`}>
      <div className="channel-heading">
        <h3 id={`${id}-title`}>{title}</h3>
        <a href={release?.html_url || fallback} aria-label={`View ${title} ${release?.tag_name || 'builds'} on GitHub`}>
          {release?.tag_name || 'GitHub'} ↗
        </a>
      </div>
      <p>{children}</p>
      <div className="packages" aria-live="polite">
        {!files.length && <p>{status}</p>}
        {files.map(({ platform, format, size, url }) => (
          <a key={url} href={url} aria-label={`Download ${title} ${release.tag_name} for ${platform}, ${format}`}>
            <span>{platform} <small>{format}</small></span>
            <small>{formatSize(size)} <b aria-hidden="true">↓</b></small>
          </a>
        ))}
      </div>
    </article>
  );
}

function Downloads() {
  const [channels, setChannels] = useState(null);
  const section = useRef(null);
  useEffect(() => {
    const controller = new AbortController();
    let timer;
    async function check() {
      timer = setTimeout(() => controller.abort(), 9000);
      const result = await loadChannels(controller.signal);
      clearTimeout(timer);
      setChannels(result);
    }
    // Wait until the user approaches downloads before contacting the API.
    const observer = new IntersectionObserver(([entry]) => {
      if (!entry.isIntersecting) return;
      observer.disconnect();
      check();
    }, { rootMargin: '600px' });
    observer.observe(section.current);
    return () => {
      observer.disconnect();
      clearTimeout(timer);
      controller.abort();
    };
  }, []);

  return (
    <section id="download" ref={section} aria-labelledby="download-title">
      <h2 id="download-title">Make the edit yours.</h2>
      <div className="channels">
        <Channel id="stable" title="Stable" channel={channels?.stable}>
          Recommended for everyday editing. Choose the package for your system.
        </Channel>
        <Channel id="beta" title="Beta" channel={channels?.beta}>
          Try the latest dev build on a copy of your project. Windows opens a log console.
        </Channel>
      </div>
      <a className="history" href={releases}>all releases &amp; changelogs ↗</a>
    </section>
  );
}

function Privacy() {
  return (
    <section id="privacy" tabIndex={-1}>
      <a href="#top">← back to Z</a>
      <h1>Privacy policy</h1>
      <p>This policy covers the Z Video Editor website, not the desktop app. You don’t need an account to browse the site or download Z.</p>
      <h2>Browsing this site</h2>
      <p>We don’t use advertising, analytics scripts or tracking cookies. The site doesn’t ask for access to your projects or upload your media. The homepage serves its fonts, images and demo from this site. The demo video loads only when you press play.</p>
      <h2>Hosting and downloads</h2>
      <p>GitHub Pages hosts this site. As you approach the downloads section, your browser requests public release information from GitHub’s API. Downloads come directly from GitHub. These requests can share your IP address, browser information and the requested URL with GitHub.</p>
      <p>GitHub manages its own logs and retention. Read the <a href="https://docs.github.com/en/site-policy/privacy-policies/github-general-privacy-statement">GitHub Privacy Statement ↗</a> for details.</p>
      <h2>Links and questions</h2>
      <p>The shader guide uses Google Fonts. Google receives browser requests for these fonts. Other linked sites have their own privacy policies.</p>
      <p>For general questions, <a href={`${github}/issues`}>contact the project on GitHub ↗</a>. Issues are public, so please don’t include personal information.</p>
    </section>
  );
}

function App() {
  const [privacy, setPrivacy] = useState(location.hash === '#privacy');
  useEffect(() => {
    const onHashChange = () => setPrivacy(location.hash === '#privacy');
    window.addEventListener('hashchange', onHashChange);
    return () => window.removeEventListener('hashchange', onHashChange);
  }, []);

  // Fragment links also work on first load and when returning from the policy.
  useLayoutEffect(() => {
    document.title = privacy ? 'Privacy policy · Z Video Editor' : 'Z Video Editor';
    const target = document.getElementById(location.hash.slice(1) || 'top');
    target?.scrollIntoView({ behavior: 'instant' });
    if (privacy) target?.focus({ preventScroll: true });
  }, [privacy]);

  return (
    <>
      <Header />
      <main>{privacy ? <Privacy /> : <><Hero /><Demo /><Downloads /></>}</main>
      <footer>
        <a href="./docs/shader_plugin_guide.html">shader plugin guide</a>
        <a href={`${github}/issues`}>report a bug</a>
        <a href="#privacy">privacy policy</a>
        <a href="https://codezey.dev">Made with <b>♥</b> from CodeZ</a>
      </footer>
    </>
  );
}

createRoot(document.getElementById('root')).render(<App />);
