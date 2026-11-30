/* myobs: categories for the filter Add menu, the Add Source type list and the command palette
 * (MyobsCategories.cpp). Upstream files call these with one line each. */
#pragma once

#include <QString>

#include <functional>

class QMenu;
class QListWidget;
class OBSBasic;

namespace myobs {

/* rebuilds the flat filter popup into search box + Recently used + category submenus */
QMenu *CategorizeFilterMenu(QMenu *popup);
/* groups the Add Source dialog type list under category headers and adds a search box */
void CategorizeSourceTypeList(QListWidget *list, int idRole, int deprecatedRole);
/* "Add Filter: <Category> > <Name>" and "Add Source: <Category> > <Name>" palette entries */
void CollectCategoryEntries(OBSBasic *main,
			    const std::function<void(const QString &kind, const QString &label, std::function<void()> run)> &add);
void InitCategories(OBSBasic *main);

} // namespace myobs
