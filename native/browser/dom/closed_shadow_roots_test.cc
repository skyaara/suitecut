// SPDX-License-Identifier: MIT
#include "dom/closed_shadow_roots.h"
#include <cassert>
#include <iostream>
#include <string>

int main() {
  int checks = 0;
  using suitecut::ClosedShadowRootIds;
  using suitecut::ClosedShadowRootMarkupCount;

  // Markup: a real root, a nested one, and the two spellings of '<'.
  assert(ClosedShadowRootMarkupCount(R"({"outerHTML":"<div></div>"})") == 0);
  ++checks;
  assert(
      ClosedShadowRootMarkupCount(
          R"({"outerHTML":"<div><template shadowrootmode=\"closed\"><b>x</b></template></div>"})") ==
      1);
  ++checks;
  assert(
      ClosedShadowRootMarkupCount(
          R"({"outerHTML":"\u003Cdiv>\u003Ctemplate shadowrootmode=\"closed\" shadowrootdelegatesfocus=\"\">)"
          R"(\u003cp>\u003ctemplate shadowrootmode=\"closed\"></template></p></template></div>"})") ==
      2);
  ++checks;
  // An open root, and page text that spells the tag, are not closed roots.
  assert(ClosedShadowRootMarkupCount(
             R"({"outerHTML":"<div><template shadowrootmode=\"open\"></template></div>)"
             R"(<p>&lt;template shadowrootmode=\"closed\"&gt;</p>"})") == 0);
  ++checks;

  // Description: the root's own id, not its host's or its children's.
  const std::string one =
      R"({"node":{"nodeId":0,"backendNodeId":4,"nodeName":"DIV","children":[)"
      R"({"nodeId":0,"backendNodeId":5,"nodeName":"SPAN","shadowRoots":[)"
      R"({"nodeId":0,"backendNodeId":6,"nodeName":"#document-fragment","children":[)"
      R"({"nodeId":0,"backendNodeId":7,"nodeName":"BUTTON","attributes":["title","a \"shadowRootType\":\"closed\" b"]}],)"
      R"("shadowRootType":"closed"}]}]}})";
  assert(ClosedShadowRootIds(one) == std::vector<int>{6});
  ++checks;
  // Nested closed roots come inner first; open and user-agent roots are left out.
  const std::string nested =
      R"({"node":{"backendNodeId":1,"shadowRoots":[{"backendNodeId":2,"children":[)"
      R"({"backendNodeId":3,"shadowRoots":[{"backendNodeId":4,"shadowRootType": "closed"}]},)"
      R"({"backendNodeId":5,"shadowRoots":[{"backendNodeId":6,"shadowRootType":"open"}]},)"
      R"({"backendNodeId":7,"shadowRoots":[{"backendNodeId":8,"shadowRootType":"user-agent"}]}],)"
      R"("shadowRootType":"closed"}]}})";
  assert((ClosedShadowRootIds(nested) == std::vector<int>{4, 2}));
  ++checks;
  // Another frame's document and a template's content are not the snapshot's.
  const std::string apart =
      R"({"node":{"backendNodeId":1,"children":[)"
      R"({"backendNodeId":2,"nodeName":"IFRAME","contentDocument":{"backendNodeId":3,"children":[)"
      R"({"backendNodeId":4,"shadowRoots":[{"backendNodeId":5,"shadowRootType":"closed"}]}]}},)"
      R"({"backendNodeId":6,"nodeName":"TEMPLATE","templateContent":{"backendNodeId":7,"children":[)"
      R"({"backendNodeId":8,"shadowRoots":[{"backendNodeId":9,"shadowRootType":"closed"}]}]}},)"
      R"({"backendNodeId":10,"shadowRoots":[{"backendNodeId":11,"shadowRootType":"closed"}]}]}})";
  assert(ClosedShadowRootIds(apart) == std::vector<int>{11});
  ++checks;
  // A page that is deep does not nest calls: 200,000 levels.
  std::string deep = R"({"node":)";
  const int levels = 200000;
  for (int i = 0; i < levels; ++i) deep += R"({"backendNodeId":1,"children":[)";
  deep += R"({"backendNodeId":9,"shadowRootType":"closed"})";
  for (int i = 0; i < levels; ++i) deep += "]}";
  deep += "}";
  assert(ClosedShadowRootIds(deep) == std::vector<int>{9});
  ++checks;
  // Cut-off or odd text does not read past the end.
  assert(ClosedShadowRootIds(R"({"backendNodeId":3,"shadowRootType":"clo)").empty());
  assert(ClosedShadowRootIds(R"(}}}"\)").empty());
  ++checks;

  // The name is the same for the process's life and not the plain one.
  assert(suitecut::ClosedShadowRootsName() == suitecut::ClosedShadowRootsName());
  assert(suitecut::ClosedShadowRootsName().size() ==
         std::string("__suitecutClosedRoots").size() + 32);
  ++checks;

  std::cout << checks << " closed shadow root checks passed\n";
}
