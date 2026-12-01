# The book: optum-book.pdf (build files go in build/).
optum-book.pdf: optum-book.tex preamble.tex chapters/*.tex
	latexmk -pdf -interaction=nonstopmode -halt-on-error -outdir=build optum-book.tex
	cp build/optum-book.pdf .

clean:
	rm -rf build optum-book.pdf
