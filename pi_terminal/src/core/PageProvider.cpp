#include "PageProvider.h"
void PageProvider::registerPage(const QString &instance, const QString &url) {
    urls_[instance] = url;
    if (!models_.contains(instance)) {
        models_[instance] = new SessionModel(this);
        owned_.insert(instance);
    }
}
void PageProvider::registerExternalModel(const QString &instance, QObject *model) {
    if (!model) return;
    // 外部模型覆盖本类创建的占位模型时，把自己那份删掉，避免两套模型并存。
    if (auto *previous = models_.value(instance)) {
        if (owned_.remove(instance)) previous->deleteLater();
    }
    models_[instance] = model;
}
void PageProvider::update(const QString &instance, const QVariantMap &data) {
    if (auto *m = qobject_cast<SessionModel *>(models_.value(instance))) m->update(data);
}
void PageProvider::remove(const QString &instance) {
    urls_.remove(instance);
    if (auto *m = models_.take(instance)) {
        if (owned_.remove(instance)) m->deleteLater();
    }
}
