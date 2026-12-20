#pragma once
// The command catalog, tokenized by the pinned official Parakeet tokenizer.
// Pre-tokenized pieces use sherpa-onnx's word-start convention. Do not spell-
// correct the final transcript: these weights influence actual native decoding.
namespace {
constexpr char kFinalHotwords[] =
    "\342\226\201tre e \342\226\201se ar ch/"
    "\342\226\201pass es/"
    "\342\226\201in p ut \342\226\201pass es/"
    "\342\226\201tar get/"
    "\342\226\201bo x \342\226\201tar get/"
    "\342\226\201point \342\226\201tar get/"
    "\342\226\201fin ish \342\226\201time/"
    "\342\226\201che ck po int/"
    "\342\226\201in p uts/"
    "\342\226\201sec ond s/"
    "\342\226\201met ers/"
    "\342\226\201cond ition/"
    "\342\226\201vel oc ity/"
    "\342\226\201up ward s/"
    "\342\226\201X/"
    "\342\226\201Y/"
    "\342\226\201Z/"
    "\342\226\201C P U/"
    "\342\226\201C U D A/"
    "\342\226\201H I P/"
    "\342\226\201app ro xim ate \342\226\201p h ys ic s/"
    "\342\226\201aut o \342\226\201rest art/"
    "\342\226\201op tim iz ed \342\226\201C P U/"
    "\342\226\201bra ke \342\226\201in p uts/"
    "\342\226\201ste ering \342\226\201in p uts/"
    "\342\226\201acc el er ator/"
    "\342\226\201che ck po int \342\226\201time/"
    "\342\226\201base \342\226\201run/"
    "\342\226\201la un ch \342\226\201spe ed/"
    "\342\226\201se ar ch \342\226\201hist ory/"
    "\342\226\201sim ul ation";
}
