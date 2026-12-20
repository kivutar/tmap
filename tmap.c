#include <u.h>
#include <libc.h>
#include <bio.h>
#include <draw.h>
#include <event.h>
#include <keyboard.h>
#include <plumb.h>

enum {
	Nset = 16,
	Nlayer = 16,
	Nundo = 32,
	Maxw = 1024,
	Pad = 4,
	Bar = 12,
};

typedef struct Tileset Tileset;
typedef struct Layer Layer;
typedef struct Undo Undo;

struct Tileset {
	char	*name;
	Image	*img;
	Image	*zimg;
	int	nx, ny;
};

struct Layer {
	char	*name;
	int	*cell;	/* -1 or set<<16 | tile */
	int	hidden;
};

struct Undo {
	Layer	layer[Nlayer];
	int	nlayer, mw, mh;
};

char *file, *dir;
int tw = 8, th = 8, mw = 32, mh = 24;
ulong bg;
Tileset set[Nset];
int nset;
Layer layer[Nlayer];
int nlayer;
int cs, cl, ct = -1;
int nmissing;
int zoom = 2, grid;
Point org;
int poff;
Rectangle mapr, panelr, statr, hbarr, vbarr;
Image *back, *gridc, *grey, *hilite;
Undo undo[Nundo];
int nundo;
int dirty;
char msg[ERRMAX];

void*
emalloc(ulong n)
{
	void *p;

	if((p = mallocz(n, 1)) == nil)
		sysfatal("malloc: %r");
	return p;
}

char*
estrdup(char *s)
{
	if((s = strdup(s)) == nil)
		sysfatal("strdup: %r");
	return s;
}

void
status(char *fmt, ...)
{
	va_list arg;

	va_start(arg, fmt);
	vsnprint(msg, sizeof msg, fmt, arg);
	va_end(arg);
}

Image*
scale(Image *i, int z)
{
	Image *t;
	uchar *a, *b;
	int w, h, x, y, n;

	w = Dx(i->r);
	h = Dy(i->r);
	a = emalloc(w*h*4);
	unloadimage(i, i->r, a, w*h*4);
	n = w*z*h*z*4;
	b = emalloc(n);
	for(y = 0; y < h*z; y++)
		for(x = 0; x < w*z; x++)
			memmove(b + (y*w*z + x)*4, a + (y/z*w + x/z)*4, 4);
	if((t = allocimage(display, Rect(0, 0, w*z, h*z), RGBA32, 0, DNofill)) == nil)
		sysfatal("allocimage: %r");
	loadimage(t, t->r, b, n);
	free(a);
	free(b);
	return t;
}

char*
path(char *name)
{
	if(name[0] == '/' || dir == nil)
		return estrdup(name);
	return smprint("%s/%s", dir, name);
}

int
loadset(Tileset *s, char *name)
{
	Image *i, *t;
	char *p;
	int fd;

	p = path(name);
	fd = open(p, OREAD);
	free(p);
	if(fd < 0)
		return -1;
	i = readimage(display, fd, 0);
	close(fd);
	if(i == nil)
		return -1;
	if((t = allocimage(display, Rect(0, 0, Dx(i->r), Dy(i->r)), RGBA32, 0, DTransparent)) == nil)
		sysfatal("allocimage: %r");
	draw(t, t->r, i, nil, i->r.min);
	freeimage(i);
	freeimage(s->img);
	freeimage(s->zimg);
	s->img = t;
	s->nx = Dx(t->r) / tw;
	s->ny = Dy(t->r) / th;
	s->zimg = scale(t, zoom);
	if(s->name != name){
		free(s->name);
		s->name = estrdup(name);
	}
	return 0;
}

void
editset(Tileset *s)
{
	char wd[512], *p;
	int fd;

	if((fd = plumbopen("send", OWRITE)) < 0){
		status("plumb: %r");
		return;
	}
	p = path(s->name);
	if(plumbsendtext(fd, "tmap", nil, getwd(wd, sizeof wd), p) < 0)
		status("plumb: %r");
	free(p);
	close(fd);
}

int
addset(char *name)
{
	if(nset == Nset){
		werrstr("too many tilesets");
		return -1;
	}
	memset(&set[nset], 0, sizeof set[0]);
	if(loadset(&set[nset], name) < 0)
		return -1;
	cs = nset++;
	return 0;
}

int
addlayer(char *name, int at)
{
	Layer *l;
	int i;

	if(nlayer == Nlayer){
		werrstr("too many layers");
		return -1;
	}
	memmove(&layer[at+1], &layer[at], (nlayer-at)*sizeof layer[0]);
	l = &layer[at];
	l->name = estrdup(name);
	l->cell = emalloc(mw*mh*sizeof l->cell[0]);
	for(i = 0; i < mw*mh; i++)
		l->cell[i] = -1;
	l->hidden = 0;
	nlayer++;
	cl = at;
	return 0;
}

int
parsecell(char *s)
{
	char *e;
	int n, t;

	if(strcmp(s, "-") == 0)
		return -1;
	n = strtol(s, &e, 10);
	if(*e++ != '.' || n < 0 || n >= nset)
		return -2;
	t = strtol(e, &e, 10);
	if(*e != 0 || t < 0 || t > 0xffff)
		return -2;
	if(t >= set[n].nx*set[n].ny)
		nmissing++;
	return n<<16 | t;
}

void
readmap(int fd)
{
	Biobuf *b;
	char *s, *f[Maxw+1];
	int n, x, y, line;

	if((b = Bfdopen(fd, OREAD)) == nil)
		sysfatal("Bfdopen: %r");
	y = 0;
	for(line = 1; (s = Brdstr(b, '\n', 1)) != nil; line++){
		n = tokenize(s, f, nelem(f));
		if(n == 0){
			free(s);
			continue;
		}
		if(strcmp(f[0], "tile") == 0 && n == 3){
			tw = atoi(f[1]);
			th = atoi(f[2]);
		}else if(strcmp(f[0], "size") == 0 && n == 3){
			mw = atoi(f[1]);
			mh = atoi(f[2]);
			if(mw <= 0 || mw > Maxw || mh <= 0)
				sysfatal("%s:%d: bad size", file, line);
		}else if(strcmp(f[0], "background") == 0 && n == 2)
			bg = strtoul(f[1], nil, 16);
		else if(strcmp(f[0], "tileset") == 0 && n == 2){
			if(addset(f[1]) < 0)
				sysfatal("%s:%d: %s: %r", file, line, f[1]);
		}else if(strcmp(f[0], "layer") == 0 && n == 2){
			if(addlayer(f[1], nlayer) < 0)
				sysfatal("%s:%d: %r", file, line);
			y = 0;
		}else if(nlayer > 0 && y < mh && n == mw){
			for(x = 0; x < mw; x++)
				if((layer[cl].cell[y*mw + x] = parsecell(f[x])) == -2)
					sysfatal("%s:%d: bad tile %s", file, line, f[x]);
			y++;
		}else
			sysfatal("%s:%d: syntax error", file, line);
		free(s);
	}
	Bterm(b);
}

void
writemap(void)
{
	Biobuf *b;
	Layer *l;
	int fd, i, x, y, c;

	if((fd = create(file, OWRITE, 0666)) < 0){
		status("%s: %r", file);
		return;
	}
	b = Bfdopen(fd, OWRITE);
	Bprint(b, "tile %d %d\nsize %d %d\nbackground %06lux\n", tw, th, mw, mh, bg);
	for(i = 0; i < nset; i++)
		Bprint(b, "tileset %q\n", set[i].name);
	for(i = 0; i < nlayer; i++){
		l = &layer[i];
		Bprint(b, "layer %q\n", l->name);
		for(y = 0; y < mh; y++)
			for(x = 0; x < mw; x++){
				c = l->cell[y*mw + x];
				if(c < 0)
					Bprint(b, "-");
				else
					Bprint(b, "%d.%d", c>>16, c & 0xffff);
				Bputc(b, x == mw-1 ? '\n' : ' ');
			}
	}
	if(Bterm(b) < 0){
		status("%s: %r", file);
		return;
	}
	dirty = 0;
	status("wrote %s", file);
}

Rectangle
tiler(int c)
{
	Tileset *s;
	int t;

	s = &set[c>>16];
	t = c & 0xffff;
	return Rect(t%s->nx*tw, t/s->nx*th, (t%s->nx+1)*tw, (t/s->nx+1)*th);
}

void
export(char *name)
{
	Image *m;
	Layer *l;
	int fd, i, x, y, c;

	if((m = allocimage(display, Rect(0, 0, mw*tw, mh*th), RGB24, 0, bg<<8 | 0xff)) == nil)
		sysfatal("allocimage: %r");
	for(i = 0; i < nlayer; i++){
		l = &layer[i];
		if(l->hidden)
			continue;
		for(y = 0; y < mh; y++)
			for(x = 0; x < mw; x++)
				if((c = l->cell[y*mw + x]) >= 0)
					draw(m, Rect(x*tw, y*th, (x+1)*tw, (y+1)*th), set[c>>16].img, nil, tiler(c).min);
	}
	fd = create(name, OWRITE, 0666);
	if(fd < 0 || writeimage(fd, m, 0) < 0)
		status("%s: %r", name);
	else
		status("exported %s", name);
	close(fd);
	freeimage(m);
}

void
freelayers(Layer *l, int n)
{
	while(n-- > 0){
		free(l[n].name);
		free(l[n].cell);
	}
}

void
pushundo(void)
{
	Undo *u;
	int i;

	if(nundo == Nundo){
		freelayers(undo[0].layer, undo[0].nlayer);
		memmove(undo, undo+1, (Nundo-1)*sizeof undo[0]);
		nundo--;
	}
	u = &undo[nundo++];
	u->nlayer = nlayer;
	u->mw = mw;
	u->mh = mh;
	for(i = 0; i < nlayer; i++){
		u->layer[i] = layer[i];
		u->layer[i].name = estrdup(layer[i].name);
		u->layer[i].cell = emalloc(mw*mh*sizeof(int));
		memmove(u->layer[i].cell, layer[i].cell, mw*mh*sizeof(int));
	}
}

void
clearundo(void)
{
	while(nundo > 0){
		nundo--;
		freelayers(undo[nundo].layer, undo[nundo].nlayer);
	}
}

int
popundo(void)
{
	Undo *u;

	if(nundo == 0)
		return 0;
	u = &undo[--nundo];
	freelayers(layer, nlayer);
	memmove(layer, u->layer, sizeof layer);
	nlayer = u->nlayer;
	mw = u->mw;
	mh = u->mh;
	if(cl >= nlayer)
		cl = nlayer > 0 ? nlayer-1 : 0;
	dirty = 1;
	return 1;
}

void
delset(int n)
{
	int i, k, *c;

	clearundo();
	for(i = 0; i < nlayer; i++)
		for(k = 0; k < mw*mh; k++){
			c = &layer[i].cell[k];
			if(*c >= 0 && *c>>16 == n)
				*c = -1;
			else if(*c >= 0 && *c>>16 > n)
				*c -= 1<<16;
		}
	if(ct >= 0 && ct>>16 >= n)
		ct = ct>>16 == n ? -1 : ct - (1<<16);
	freeimage(set[n].img);
	freeimage(set[n].zimg);
	free(set[n].name);
	memmove(&set[n], &set[n+1], (nset-n-1)*sizeof set[0]);
	nset--;
	if(cs >= nset && cs > 0)
		cs--;
}

void
resize(int w, int h)
{
	int *c, i, x, y;

	pushundo();
	for(i = 0; i < nlayer; i++){
		c = emalloc(w*h*sizeof c[0]);
		for(y = 0; y < h; y++)
			for(x = 0; x < w; x++)
				c[y*w + x] = x < mw && y < mh ? layer[i].cell[y*mw + x] : -1;
		free(layer[i].cell);
		layer[i].cell = c;
	}
	mw = w;
	mh = h;
	dirty = 1;
}

Rectangle
cellr(Point p)
{
	p = addpt(mapr.min, Pt((p.x - org.x)*tw*zoom, (p.y - org.y)*th*zoom));
	return Rpt(p, addpt(p, Pt(tw*zoom, th*zoom)));
}

void
drawcell(Point p)
{
	Rectangle r, t;
	int i, c;

	r = cellr(p);
	if(!rectXrect(r, mapr))
		return;
	replclipr(screen, 0, mapr);
	draw(screen, r, back, nil, ZP);
	for(i = 0; i < nlayer; i++)
		if(!layer[i].hidden && (c = layer[i].cell[p.y*mw + p.x]) >= 0){
			t = tiler(c);
			draw(screen, r, set[c>>16].zimg, nil, mulpt(t.min, zoom));
		}
	if(grid){
		draw(screen, Rect(r.min.x, r.min.y, r.max.x, r.min.y+1), gridc, nil, ZP);
		draw(screen, Rect(r.min.x, r.min.y, r.min.x+1, r.max.y), gridc, nil, ZP);
	}
	replclipr(screen, 0, screen->r);
}

void
drawmap(void)
{
	int x, y;

	draw(screen, mapr, display->black, nil, ZP);
	for(y = org.y; y < mh && y < org.y + Dy(mapr)/(th*zoom) + 1; y++)
		for(x = org.x; x < mw && x < org.x + Dx(mapr)/(tw*zoom) + 1; x++)
			drawcell(Pt(x, y));
}

Rectangle
rowr(int k)
{
	int h;

	h = font->height + 2;
	return Rect(panelr.min.x, panelr.min.y + Pad + k*h, panelr.max.x, panelr.min.y + Pad + (k+1)*h);
}

Rectangle
layerr(int i)
{
	return rowr(nlayer - i);
}

Rectangle
setr(int i)
{
	return rowr(nlayer + 2 + i);
}

Rectangle
boxr(Rectangle r)
{
	return Rect(r.min.x + Pad, r.min.y + 2, r.min.x + Pad + Dy(r) - 4, r.max.y - 2);
}

Rectangle
imgr(void)
{
	Rectangle r;

	r = panelr;
	r.min.y = rowr(nlayer + nset + 2).min.y + Pad;
	return r;
}

Point
panelpt(void)
{
	Rectangle r;

	r = imgr();
	return Pt(r.min.x + Pad, r.min.y - poff);
}

void
drawrow(Rectangle r, char *name, Image *ink, int active, int box)
{
	Rectangle b;
	int x;

	if(active)
		draw(screen, r, hilite, nil, ZP);
	x = r.min.x + Pad;
	if(box >= 0){
		b = boxr(r);
		border(screen, b, 1, display->black, ZP);
		if(box)
			draw(screen, insetrect(b, 2), display->black, nil, ZP);
		x = b.max.x + Pad;
	}
	string(screen, Pt(x, r.min.y + 1), ink, ZP, font, name);
}

void
drawpanel(void)
{
	Tileset *s;
	Rectangle r;
	Point p;
	int i;

	draw(screen, panelr, display->white, nil, ZP);
	drawrow(rowr(0), "layers", grey, 0, -1);
	for(i = 0; i < nlayer; i++)
		drawrow(layerr(i), layer[i].name, display->black, i == cl, !layer[i].hidden);
	drawrow(rowr(nlayer + 1), "tilesets", grey, 0, -1);
	for(i = 0; i < nset; i++)
		drawrow(setr(i), set[i].name, display->black, i == cs, -1);
	if(nset == 0)
		return;
	s = &set[cs];
	p = panelpt();
	r = rectaddpt(s->zimg->r, p);
	replclipr(screen, 0, imgr());
	draw(screen, r, s->zimg, nil, ZP);
	if(ct >= 0 && ct>>16 == cs){
		r = tiler(ct);
		r = rectaddpt(Rpt(mulpt(r.min, zoom), mulpt(r.max, zoom)), p);
		border(screen, r, 2, display->black, ZP);
		border(screen, insetrect(r, 2), 1, display->white, ZP);
	}
	replclipr(screen, 0, screen->r);
}

void
drawstatus(void)
{
	char buf[256], t[32];

	if(ct < 0)
		strcpy(t, "erase");
	else
		snprint(t, sizeof t, "%d.%d", ct>>16, ct & 0xffff);
	snprint(buf, sizeof buf, "tile %s  %s", t, msg);
	draw(screen, statr, display->white, nil, ZP);
	string(screen, addpt(statr.min, Pt(Pad, Pad)), display->black, ZP, font, buf);
}

int
visw(void)
{
	return Dx(mapr) / (tw*zoom);
}

int
vish(void)
{
	return Dy(mapr) / (th*zoom);
}

void
drawbar(Rectangle r, int horiz, int o, int vis, int total)
{
	int n, a, b;

	draw(screen, r, grey, nil, ZP);
	n = horiz ? Dx(r) : Dy(r);
	a = o*n / total;
	b = (o+vis)*n / total;
	if(b > n)
		b = n;
	if(horiz)
		r = Rect(r.min.x + a, r.min.y + 1, r.min.x + b, r.max.y - 1);
	else
		r = Rect(r.min.x + 1, r.min.y + a, r.max.x - 1, r.min.y + b);
	draw(screen, r, display->white, nil, ZP);
}

/* acme style: button 1 back, button 3 forward, by how far down the bar; button 2 jumps there */
int
scroll(int but, int pos, int n, int o, int vis, int total)
{
	int d;

	d = pos*vis / n;
	if(d < 1)
		d = 1;
	switch(but){
	case 1:
		return o - d;
	case 2:
		return pos*total/n - vis/2;
	case 4:
		return o + d;
	}
	return o;
}

void
redraw(void)
{
	drawmap();
	drawbar(hbarr, 1, org.x, visw(), mw);
	drawbar(vbarr, 0, org.y, vish(), mh);
	drawpanel();
	drawstatus();
}

void
layout(void)
{
	int i, w;

	statr = screen->r;
	statr.min.y = statr.max.y - font->height - 2*Pad;
	w = stringwidth(font, "tilesets");
	for(i = 0; i < nlayer; i++)
		if(stringwidth(font, layer[i].name) + font->height + Pad > w)
			w = stringwidth(font, layer[i].name) + font->height + Pad;
	for(i = 0; i < nset; i++)
		if(stringwidth(font, set[i].name) > w)
			w = stringwidth(font, set[i].name);
	if(nset > 0 && Dx(set[cs].zimg->r) > w)
		w = Dx(set[cs].zimg->r);
	w += 2*Pad;
	if(w > Dx(screen->r)/2)
		w = Dx(screen->r)/2;
	panelr = Rect(screen->r.max.x - w, screen->r.min.y, screen->r.max.x, statr.min.y);
	mapr = Rect(screen->r.min.x + Bar, screen->r.min.y, panelr.min.x, statr.min.y - Bar);
	vbarr = Rect(screen->r.min.x, mapr.min.y, mapr.min.x, mapr.max.y);
	hbarr = Rect(mapr.min.x, mapr.max.y, mapr.max.x, statr.min.y);
	if(org.x > mw - visw())
		org.x = mw - visw();
	if(org.y > mh - vish())
		org.y = mh - vish();
	if(org.x < 0)
		org.x = 0;
	if(org.y < 0)
		org.y = 0;
	if(poff < 0)
		poff = 0;
}

void
setzoom(int z)
{
	int i;

	if(z < 1 || z > 8)
		return;
	zoom = z;
	for(i = 0; i < nset; i++){
		freeimage(set[i].zimg);
		set[i].zimg = scale(set[i].img, zoom);
	}
}

void
eresized(int new)
{
	if(new && getwindow(display, Refnone) < 0)
		sysfatal("getwindow: %r");
	layout();
	redraw();
	flushimage(display, 1);
}

void
setcell(Point p)
{
	if(nlayer == 0 || p.x < 0 || p.y < 0 || p.x >= mw || p.y >= mh)
		return;
	if(layer[cl].cell[p.y*mw + p.x] == ct)
		return;
	layer[cl].cell[p.y*mw + p.x] = ct;
	dirty = 1;
	drawcell(p);
}

void
paint(Point a, Point b)
{
	int dx, dy, sx, sy, e, e2;

	dx = abs(b.x - a.x);
	dy = -abs(b.y - a.y);
	sx = a.x < b.x ? 1 : -1;
	sy = a.y < b.y ? 1 : -1;
	e = dx + dy;
	for(;;){
		setcell(a);
		if(eqpt(a, b))
			break;
		e2 = 2*e;
		if(e2 >= dy){
			e += dy;
			a.x += sx;
		}
		if(e2 <= dx){
			e += dx;
			a.y += sy;
		}
	}
}

Point
s2c(Point p)
{
	p = subpt(p, mapr.min);
	return addpt(org, Pt(p.x/(tw*zoom), p.y/(th*zoom)));
}

void
pickset(Point p)
{
	Tileset *s;

	s = &set[cs];
	p = subpt(p, panelpt());
	if(p.x < 0 || p.y < 0)
		return;
	p = Pt(p.x/(tw*zoom), p.y/(th*zoom));
	if(p.x < s->nx && p.y < s->ny)
		ct = cs<<16 | p.y*s->nx + p.x;
}

void
panelclick(Point p)
{
	int i;

	for(i = 0; i < nlayer; i++)
		if(ptinrect(p, layerr(i))){
			if(ptinrect(p, boxr(layerr(i))))
				layer[i].hidden = !layer[i].hidden;
			else
				cl = i;
			return;
		}
	for(i = 0; i < nset; i++)
		if(ptinrect(p, setr(i))){
			cs = i;
			poff = 0;
			return;
		}
	if(nset > 0 && ptinrect(p, imgr()))
		pickset(p);
}

int
ask(char *q, char *buf, Mouse *m)
{
	return eenter(q, buf, 256, m) > 0;
}

void
menuexport(Mouse *m)
{
	char buf[256];
	int n;

	n = strlen(file);
	if(n > 4 && strcmp(file+n-4, ".map") == 0)
		n -= 4;
	snprint(buf, sizeof buf, "%.*s.img", n, file);
	if(ask("export", buf, m))
		export(buf);
}

void
setbg(void)
{
	freeimage(back);
	if((back = allocimage(display, Rect(0,0,1,1), RGB24, 1, bg<<8 | 0xff)) == nil)
		sysfatal("allocimage: %r");
}

void
menubg(Mouse *m)
{
	char buf[256];

	snprint(buf, sizeof buf, "%06lux", bg);
	if(!ask("background", buf, m))
		return;
	bg = strtoul(buf, nil, 16) & 0xffffff;
	setbg();
	dirty = 1;
}

void
menusize(Mouse *m)
{
	char buf[256], *e;
	int w, h;

	snprint(buf, sizeof buf, "%dx%d", mw, mh);
	if(!ask("size", buf, m))
		return;
	w = strtol(buf, &e, 10);
	if(*e++ != 'x' || w <= 0 || w > Maxw || (h = strtol(e, nil, 10)) <= 0)
		status("bad size");
	else
		resize(w, h);
}

void
key(Rune k)
{
	static int warned;

	switch(k){
	case 'w':
		writemap();
		break;
	case 'u':
		popundo();
		break;
	case 'l':
		if(nlayer > 0)
			cl = (cl+1) % nlayer;
		break;
	case 'h':
		if(nlayer > 0)
			layer[cl].hidden = !layer[cl].hidden;
		break;
	case 't':
		if(nset > 0)
			cs = (cs+1) % nset;
		poff = 0;
		break;
	case 'x':
		ct = -1;
		break;
	case 'g':
		grid = !grid;
		break;
	case '+':
	case '=':
		setzoom(zoom+1);
		break;
	case '-':
		setzoom(zoom-1);
		break;
	case Kleft:
		org.x -= 4;
		break;
	case Kright:
		org.x += 4;
		break;
	case Kup:
		org.y -= 4;
		break;
	case Kdown:
		org.y += 4;
		break;
	case 'q':
	case Kdel:
		if(dirty && !warned){
			warned = 1;
			status("unsaved changes");
			break;
		}
		exits(nil);
	default:
		return;
	}
	layout();
	redraw();
}

int
layerat(Point p)
{
	int i;

	for(i = 0; i < nlayer; i++)
		if(ptinrect(p, layerr(i)))
			return i;
	return -1;
}

int
setat(Point p)
{
	int i;

	for(i = 0; i < nset; i++)
		if(ptinrect(p, setr(i)))
			return i;
	return -1;
}

void
layermenu(Mouse *m)
{
	static char *items[] = {"new", "rename", "delete", "up", "down", nil};
	static Menu menu = {items};
	char buf[256];
	Layer l;
	int i, n;

	if((i = layerat(m->xy)) >= 0)
		cl = i;
	drawpanel();
	n = emenuhit(3, m, &menu);
	if(n < 0 || n > 0 && nlayer == 0)
		return;
	switch(n){
	case 0:
		buf[0] = 0;
		if(!ask("layer", buf, m))
			return;
		pushundo();
		if(addlayer(buf, nlayer > 0 ? cl+1 : 0) < 0)
			status("%r");
		break;
	case 1:
		snprint(buf, sizeof buf, "%s", layer[cl].name);
		if(!ask("rename", buf, m))
			return;
		pushundo();
		free(layer[cl].name);
		layer[cl].name = estrdup(buf);
		break;
	case 2:
		pushundo();
		freelayers(&layer[cl], 1);
		memmove(&layer[cl], &layer[cl+1], (nlayer-cl-1)*sizeof layer[0]);
		nlayer--;
		if(cl >= nlayer && cl > 0)
			cl--;
		break;
	case 3:
	case 4:
		i = n == 3 ? cl+1 : cl-1;
		if(i < 0 || i >= nlayer)
			return;
		pushundo();
		l = layer[cl];
		layer[cl] = layer[i];
		layer[i] = l;
		cl = i;
		break;
	}
	dirty = 1;
}

void
setmenu(Mouse *m)
{
	static char *items[] = {"add", "edit", "reload", "delete", nil};
	static Menu menu = {items};
	char buf[256];
	int i, n;

	if((i = setat(m->xy)) >= 0 && i != cs){
		cs = i;
		poff = 0;
		layout();
		redraw();
	}
	n = emenuhit(3, m, &menu);
	if(n < 0 || n > 0 && nset == 0)
		return;
	switch(n){
	case 0:
		buf[0] = 0;
		if(!ask("tileset", buf, m))
			return;
		if(addset(buf) < 0){
			status("%s: %r", buf);
			return;
		}
		dirty = 1;
		break;
	case 1:
		editset(&set[cs]);
		break;
	case 2:
		if(loadset(&set[cs], set[cs].name) < 0)
			status("%s: %r", set[cs].name);
		else
			status("reloaded %s", set[cs].name);
		break;
	case 3:
		status("deleted %s, no undo", set[cs].name);
		delset(cs);
		dirty = 1;
		break;
	}
}

char *items[] = {"write", "export", "undo", "size", "background", "grid", "exit", nil};
Menu menu = {items};

void
mouse(Mouse *m)
{
	static int obut;
	static Point last;
	Point p;

	if(m->buttons & 7 && (ptinrect(m->xy, hbarr) || ptinrect(m->xy, vbarr))){
		if(m->buttons != obut || m->buttons == 2){
			if(ptinrect(m->xy, hbarr))
				org.x = scroll(m->buttons, m->xy.x - hbarr.min.x, Dx(hbarr), org.x, visw(), mw);
			else
				org.y = scroll(m->buttons, m->xy.y - vbarr.min.y, Dy(vbarr), org.y, vish(), mh);
			layout();
			redraw();
		}
		obut = m->buttons;
		return;
	}
	if(m->buttons & 4){
		if(ptinrect(m->xy, panelr) && m->xy.y < rowr(nlayer + 1).min.y)
			layermenu(m);
		else if(ptinrect(m->xy, panelr))
			setmenu(m);
		else switch(emenuhit(3, m, &menu)){
		case 0: key('w'); break;
		case 1: menuexport(m); break;
		case 2: key('u'); break;
		case 3: menusize(m); break;
		case 4: menubg(m); break;
		case 5: key('g'); break;
		case 6: key('q'); break;
		}
		layout();
		redraw();
		obut = 0;
		return;
	}
	if(m->buttons & (8|16)){
		if(ptinrect(m->xy, panelr))
			poff += m->buttons & 8 ? -th*zoom : th*zoom;
		else
			org.y += m->buttons & 8 ? -1 : 1;
		layout();
		redraw();
		return;
	}
	p = s2c(m->xy);
	if(m->buttons & 1){
		if(ptinrect(m->xy, mapr)){
			if((obut & 1) == 0){
				pushundo();
				last = p;
			}
			paint(last, p);
			last = p;
		}else if((obut & 1) == 0 && ptinrect(m->xy, panelr)){
			panelclick(m->xy);
			layout();
			redraw();
		}
	}else if(m->buttons & 2 && ptinrect(m->xy, mapr) && nlayer > 0
	&& p.x < mw && p.y < mh){
		ct = layer[cl].cell[p.y*mw + p.x];
		if(ct >= 0)
			cs = ct>>16;
		layout();
		redraw();
	}
	obut = m->buttons;
}

void
usage(void)
{
	fprint(2, "usage: %s [-t wxh] [-s wxh] file [tileset...]\n", argv0);
	exits("usage");
}

void
size(char *s, int *w, int *h)
{
	*w = strtol(s, &s, 10);
	if(*s++ != 'x')
		usage();
	*h = strtol(s, nil, 10);
	if(*w <= 0 || *h <= 0)
		usage();
}

void
main(int argc, char *argv[])
{
	Event e;
	char *p;
	int fd, i;

	ARGBEGIN{
	case 't':
		size(EARGF(usage()), &tw, &th);
		break;
	case 's':
		size(EARGF(usage()), &mw, &mh);
		break;
	default:
		usage();
	}ARGEND
	if(argc < 1)
		usage();
	file = argv[0];
	if((p = strrchr(file, '/')) != nil)
		dir = smprint("%.*s", (int)(p - file), file);
	quotefmtinstall();

	if(initdraw(nil, nil, "tmap") < 0)
		sysfatal("initdraw: %r");
	if((fd = open(file, OREAD)) >= 0){
		readmap(fd);
		close(fd);
		if(nmissing > 0)
			status("%d cells use missing tiles", nmissing);
	}else
		addlayer("bg", 0);
	for(i = 1; i < argc; i++)
		if(addset(argv[i]) < 0)
			sysfatal("%s: %r", argv[i]);
	cs = cl = 0;
	setbg();
	gridc = allocimage(display, Rect(0,0,1,1), RGB24, 1, 0x00ffffff);
	grey = allocimage(display, Rect(0,0,1,1), RGB24, 1, 0x777777ff);
	hilite = allocimage(display, Rect(0,0,1,1), RGB24, 1, 0xaaccffff);
	if(gridc == nil || grey == nil || hilite == nil)
		sysfatal("allocimage: %r");

	einit(Emouse|Ekeyboard);
	layout();
	redraw();
	flushimage(display, 1);
	for(;;){
		switch(event(&e)){
		case Emouse:
			mouse(&e.mouse);
			break;
		case Ekeyboard:
			key(e.kbdc);
			break;
		}
		flushimage(display, 1);
	}
}
